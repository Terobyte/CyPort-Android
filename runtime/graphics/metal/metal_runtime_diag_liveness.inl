// Part of metal_runtime.cpp: render-target liveness diagnostics (CYP_LIVENESS, marker cyport_liveness).
// Included there, inside namespace cyport::gfx::metal and its anonymous namespace, after the frame probe.
//
// Question: which render passes write targets nobody reads before they are overwritten (work that could be skipped)?
// Every kEvery presents, one preparation frame collects the images used as attachments, then two frames record
// events per command buffer, merged into one sequence in commit order (the queue order of the GPU):
//   W  a pass writes attachment (image, mip, layer); a pass that loads the attachment first reads the image;
//   R  a draw or dispatch reaches the image: direct texture slots, or the game's descriptor tables (top-level argument
//      buffer, index 2, read as in frame_probe::bound_textures); a blit copies from or to it; a present shows it.
// Reads are over-approximated (a texture in a table may never be sampled), never under-approximated on purpose: a
// pass is reported dead only when every output was overwritten or discarded with no reach in between. A table
// longer than kMaxTableEntries is cut and counted ("cut tables"): then the result is not trustworthy.
// Reported for the passes of the first recorded frame; the second frame only serves as "read later".
namespace liveness {
constexpr uint64_t kEvery = 300;
constexpr uint32_t kMaxCaptures = 6;
// A capture starts only after a frame with at least this many draws: the AS-12 braindance draws 5100-6900 a frame,
// menus and loading screens under 300. 0.1.333 started at present 300 and spent all 6 captures before the game
// left its intro (present ~1830).
constexpr uint64_t kMinDraws = 4500;
uint64_t g_last_total_draws = 0;
constexpr uint32_t kMaxTop = 64;
constexpr uint32_t kMaxTableEntries = 1u << 17;

int mode() {
    static const int m = [] {
        const char* e = ::getenv("CYP_LIVENESS");
        return (e && *e && *e != '0') ? 1 : 0;
    }();
    return m;
}

struct Ev {
    uint8_t write = 0;
    uint8_t store = 0;   // write: the pass keeps what it wrote
    uint8_t att = 0;     // write: attachment index (8 = depth / stencil)
    uint32_t pass = 0;   // write: index in g_passes
    uint64_t image = 0;
    uint32_t mip = 0, layer = 0;
};
struct PassInfo {
    uint64_t frame = 0;
    uint32_t w = 0, h = 0, fmt0 = 0, draws = 0, n_att = 0;
    uint64_t images[9]{};
    std::string tag;
    char status[9]{};  // per attachment: R read, O overwritten unread, D discarded, E unread at the end
};
struct TableCache {
    uint64_t gen = ~0ull;
    std::vector<uint64_t> all;     // every live image in the table
    std::vector<uint64_t> rt;      // those used as attachments (as of gen)
};

std::mutex g_mtx;
std::atomic<uint64_t> g_prep{0}, g_first{0};  // present count of the preparation frame / first recorded frame
uint64_t g_next_at = kEvery;
uint32_t g_done = 0;
std::unordered_set<uint64_t> g_rt;  // images used as attachments
uint64_t g_rt_gen = 0;
std::unordered_map<const void*, std::vector<Ev>> g_cb_events;
std::unordered_map<const void*, uint32_t> g_enc_pass;
std::unordered_map<uint64_t, TableCache> g_tables;
std::vector<Ev> g_seq;
std::vector<PassInfo> g_passes;
uint64_t g_cut_tables = 0, g_draws = 0, g_dispatches = 0;

inline uint64_t now_frame() { return g_present_count.load(std::memory_order_relaxed); }
inline bool preparing() {
    return mode() && g_prep.load(std::memory_order_relaxed) == now_frame() && now_frame() != 0;
}
inline bool recording() {
    if (!mode()) return false;
    const uint64_t f = g_first.load(std::memory_order_relaxed), p = now_frame();
    return f && (p == f || p == f + 1);
}

uint64_t image_of_slot(uint64_t id) {
    std::lock_guard lock(g_bindless_mtx);
    const SlotDiag* d = slot_diag_locked(id);
    return (d && (d->state == 1 || d->state == 2)) ? d->image : 0;
}

// Images of `rt` reached by one table (cached per capture).
const std::vector<uint64_t>& table_images_locked(uint64_t table) {
    TableCache& c = g_tables[table];
    if (c.gen == ~0ull) {
        for (uint32_t i = 0; i < kMaxTableEntries; ++i) {
            uint64_t id = 0;
            if (!read_gpu_qword_fast(table + 24ull * i + 8, id)) break;
            if (i + 1 == kMaxTableEntries) ++g_cut_tables;
            if (id < 0x10000001ULL || id - 0x10000001ULL >= kMaxBindlessTextures) continue;
            if (const uint64_t img = image_of_slot(id)) c.all.push_back(img);
        }
        std::sort(c.all.begin(), c.all.end());
        c.all.erase(std::unique(c.all.begin(), c.all.end()), c.all.end());
    }
    if (c.gen != g_rt_gen) {
        c.rt.clear();
        for (uint64_t img : c.all)
            if (g_rt.count(img)) c.rt.push_back(img);
        c.gen = g_rt_gen;
    }
    return c.rt;
}

// `seen`: images already noted for this draw / dispatch (no deduplication across them: an encoder pointer can be
// reused, and a read after a later write must not be lost).
void add_read_locked(const void* cb, std::vector<uint64_t>* seen, uint64_t img, const PassInfo* own) {
    if (!img || !g_rt.count(img)) return;
    if (own) {
        for (uint32_t i = 0; i < 9; ++i)
            if (own->images[i] == img) return;  // the pass's own attachment (feedback), not a later reader
    }
    if (seen) {
        if (std::find(seen->begin(), seen->end(), img) != seen->end()) return;
        seen->push_back(img);
    }
    Ev e;
    e.image = img;
    g_cb_events[cb].push_back(e);
}

// Everything a stage can reach (only while recording).
void note_stage(const void* cb, std::vector<uint64_t>* seen, const StageArgs& a, const PassInfo* own) {
    for (uint32_t t = 0; t < 64; ++t)
        if (a.textures[t]) add_read_locked(cb, seen, image_of_slot(0x10000001ULL + a.textures[t]), own);
    // buffers[0]: the resource descriptor heap of SM 6.6 shaders (Metal shader converter bind point 0), read as one table.
    if (a.buffers[0])
        for (uint64_t img : table_images_locked(a.buffers[0])) add_read_locked(cb, seen, img, own);
    const uint64_t top = a.buffers[2];
    if (!top) return;
    for (uint32_t q = 0; q < kMaxTop; ++q) {
        uint64_t table = 0;
        if (!read_gpu_qword(top + 8ull * q, table)) break;
        if (!table) continue;
        for (uint64_t img : table_images_locked(table)) add_read_locked(cb, seen, img, own);
    }
}

// Render pass begin: called with the resolved attachments.
void on_pass(CypMTLCommandBuffer* cb, const void* enc, CypMTLRenderPassColorAttachment* const* catts, uint32_t n_catts,
             CypMTLRenderPassColorAttachment* da, CypMTLRenderPassColorAttachment* sa, VkExtent2D ext) {
    const bool prep = preparing(), rec = recording();
    if (!prep && !rec) return;
    std::lock_guard lock(g_mtx);
    auto add_rt = [&](CypMTLTexture* t) {
        if (t && t->vk_img.image != VK_NULL_HANDLE && g_rt.insert(reinterpret_cast<uint64_t>(t->vk_img.image)).second)
            ++g_rt_gen;
    };
    for (uint32_t i = 0; i < n_catts; ++i)
        if (catts[i]) add_rt(catts[i]->texture);
    if (da) add_rt(da->texture);
    if (sa) add_rt(sa->texture);
    if (!rec) return;
    PassInfo p;
    p.frame = now_frame();
    p.w = ext.width;
    p.h = ext.height;
    const uint32_t idx = static_cast<uint32_t>(g_passes.size());
    std::vector<Ev>& out = g_cb_events[cb];
    auto write = [&](CypMTLRenderPassColorAttachment* a, uint8_t att, bool load, bool store) {
        CypMTLTexture* t = a->texture;
        if (!t || t->vk_img.image == VK_NULL_HANDLE) return;
        const uint64_t img = reinterpret_cast<uint64_t>(t->vk_img.image);
        if (load) {
            Ev r;
            r.image = img;
            out.push_back(r);
        }
        Ev w;
        w.write = 1;
        w.store = store ? 1 : 0;
        w.att = att;
        w.pass = idx;
        w.image = img;
        w.mip = t->view_base_mip + static_cast<uint32_t>(a->level);
        w.layer = t->view_base_layer + static_cast<uint32_t>(a->slice);
        out.push_back(w);
        p.images[att] = img;
        ++p.n_att;
        if (att < 8 && !p.fmt0) p.fmt0 = static_cast<uint32_t>(t->vk_img.format);
    };
    for (uint32_t i = 0; i < n_catts && i < 8; ++i)
        if (catts[i]) write(catts[i], static_cast<uint8_t>(i), catts[i]->load_action == 1, catts[i]->store_action != 0);
    if (da || sa) {
        CypMTLRenderPassColorAttachment* dsa = da ? da : sa;
        const bool load = (da && da->load_action == 1) || (sa && sa->load_action == 1);
        const bool store = (da && da->store_action != 0) || (sa && sa->store_action != 0);
        write(dsa, 8, load, store);
    }
    g_passes.push_back(std::move(p));
    g_enc_pass[enc] = idx;
}

template <class Enc>
void on_draw(Enc* enc) {
    if (!enc || !recording()) return;
    std::lock_guard lock(g_mtx);
    auto it = g_enc_pass.find(enc);
    PassInfo* own = it != g_enc_pass.end() ? &g_passes[it->second] : nullptr;
    if (own && own->draws++ == 0 && enc->active_pso) {
        own->tag = trace_fn_tag(enc->active_pso->vertex_fn) + "+" + trace_fn_tag(enc->active_pso->fragment_fn);
    }
    ++g_draws;
    std::vector<uint64_t> seen;
    note_stage(enc->cmd_buf, &seen, enc->vs_args, own);
    note_stage(enc->cmd_buf, &seen, enc->fs_args, own);
}

void on_dispatch(CypMTLComputeCommandEncoder* enc) {
    if (!enc || !recording()) return;
    std::lock_guard lock(g_mtx);
    ++g_dispatches;
    std::vector<uint64_t> seen;
    note_stage(enc->cmd_buf, &seen, enc->cs_args, nullptr);
}

// Blits, presents: the texture counts as read (whole image).
void on_texture_use(CypMTLCommandBuffer* cb, const CypMTLTexture* t) {
    if (!cb || !t || t->vk_img.image == VK_NULL_HANDLE || !recording()) return;
    std::lock_guard lock(g_mtx);
    add_read_locked(cb, nullptr, reinterpret_cast<uint64_t>(t->vk_img.image), nullptr);
}

void on_commit(CypMTLCommandBuffer* cb) {
    if (!mode()) return;
    std::lock_guard lock(g_mtx);
    auto it = g_cb_events.find(cb);
    if (it == g_cb_events.end()) return;
    g_seq.insert(g_seq.end(), it->second.begin(), it->second.end());
    g_cb_events.erase(it);
}

void analyze_locked(uint64_t first) {
    // pending writes by (image, mip, layer)
    std::map<std::tuple<uint64_t, uint32_t, uint32_t>, std::pair<uint32_t, uint8_t>> pending;
    for (const Ev& e : g_seq) {
        if (!e.write) {
            auto lo = pending.lower_bound({e.image, 0, 0});
            while (lo != pending.end() && std::get<0>(lo->first) == e.image) {
                g_passes[lo->second.first].status[lo->second.second] = 'R';
                lo = pending.erase(lo);
            }
            continue;
        }
        const auto key = std::make_tuple(e.image, e.mip, e.layer);
        auto it = pending.find(key);
        if (it != pending.end()) {
            g_passes[it->second.first].status[it->second.second] = 'O';
            pending.erase(it);
        }
        if (e.store) {
            pending[key] = {e.pass, e.att};
        } else {
            g_passes[e.pass].status[e.att] = 'D';
        }
    }
    for (auto& [k, v] : pending) g_passes[v.first].status[v.second] = 'E';

    uint32_t n = 0, dead = 0, unread = 0, dead_draws = 0, unread_draws = 0, all_draws = 0;
    std::vector<const PassInfo*> list;
    for (const PassInfo& p : g_passes) {
        if (p.frame != first) continue;
        ++n;
        all_draws += p.draws;
        bool any_r = false, any_e = false, any = false;
        for (uint32_t i = 0; i < 9; ++i) {
            if (!p.images[i]) continue;
            any = true;
            any_r |= p.status[i] == 'R' || p.status[i] == 0;
            any_e |= p.status[i] == 'E';
        }
        if (!any || any_r) continue;
        if (any_e) {
            ++unread;
            unread_draws += p.draws;
        } else {
            ++dead;
            dead_draws += p.draws;
        }
        list.push_back(&p);
    }
    size_t reach_sum = 0, reach_max = 0;
    for (auto& [t, c] : g_tables) {
        reach_sum += c.rt.size();
        reach_max = std::max(reach_max, c.rt.size());
    }
    CYP_LOGW(kTag, "Liveness f=%llu: reach of a table: %zu attachment images in all, %.1f per table on average, %zu at "
             "most (near the total = every draw reaches every target: inconclusive)",
             static_cast<unsigned long long>(first), g_rt.size(),
             g_tables.empty() ? 0.0 : static_cast<double>(reach_sum) / static_cast<double>(g_tables.size()), reach_max);
    CYP_LOGW(kTag, "Liveness f=%llu: %u passes, %u draws, %llu draws + %llu dispatches recorded over 2 frames, %zu tables, "
             "%llu cut tables | dead (every output overwritten or discarded unread): %u passes, %u draws | unread through "
             "the next frame: %u passes, %u draws",
             static_cast<unsigned long long>(first), n, all_draws, static_cast<unsigned long long>(g_draws),
             static_cast<unsigned long long>(g_dispatches), g_tables.size(), static_cast<unsigned long long>(g_cut_tables),
             dead, dead_draws, unread, unread_draws);
    std::sort(list.begin(), list.end(), [](const PassInfo* a, const PassInfo* b) { return a->draws > b->draws; });
    for (size_t i = 0; i < list.size() && i < 40; ++i) {
        const PassInfo* p = list[i];
        std::string st;
        for (uint32_t a = 0; a < 9; ++a) {
            if (!p->images[a]) continue;
            st += a == 8 ? " ds:" : (" c" + std::to_string(a) + ":");
            st += p->status[a] ? p->status[a] : '?';
        }
        CYP_LOGW(kTag, "Liveness pass #%u %ux%u fmt%u draws %u %s |%s", static_cast<unsigned>(p - g_passes.data()), p->w,
                 p->h, p->fmt0, p->draws, p->tag.c_str(), st.c_str());
    }
}

// After every present (fnum = the new present count).
void on_present(uint64_t fnum) {
    if (!mode() || g_done >= kMaxCaptures) return;
    std::lock_guard lock(g_mtx);
    const uint64_t first = g_first.load(std::memory_order_relaxed);
    if (first && fnum == first + 4) {
        analyze_locked(first);
        g_seq.clear();
        g_passes.clear();
        g_cb_events.clear();
        g_enc_pass.clear();
        g_tables.clear();
        g_cut_tables = g_draws = g_dispatches = 0;
        g_first.store(0, std::memory_order_relaxed);
        ++g_done;
        g_next_at = fnum + kEvery;
        return;
    }
    const uint64_t total = g_total_draw_count.load(std::memory_order_relaxed);
    const uint64_t frame_draws = total - g_last_total_draws;
    g_last_total_draws = total;
    if (!first && fnum >= g_next_at && frame_draws >= kMinDraws && g_prep.load(std::memory_order_relaxed) == 0) {
        g_prep.store(fnum, std::memory_order_relaxed);
        return;
    }
    if (g_prep.load(std::memory_order_relaxed) && fnum == g_prep.load(std::memory_order_relaxed) + 1) {
        g_prep.store(0, std::memory_order_relaxed);
        g_first.store(fnum, std::memory_order_relaxed);
    }
}
}  // namespace liveness
