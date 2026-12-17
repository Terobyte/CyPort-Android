package com.cyport.android

import android.content.Context
import android.view.SurfaceView

/** SurfaceView that keeps the given aspect ratio inside the space its parent offers. */
internal class GameAspectSurfaceView(ctx: Context, private var aw: Int, private var ah: Int) : SurfaceView(ctx) {
    /** A new aspect ratio (the game's screen changed its size): the view is measured again. */
    fun setAspect(w: Int, h: Int) {
        if (w == aw && h == ah) return
        aw = w
        ah = h
        requestLayout()
    }

    override fun onMeasure(widthMeasureSpec: Int, heightMeasureSpec: Int) {
        val w = MeasureSpec.getSize(widthMeasureSpec)
        val h = MeasureSpec.getSize(heightMeasureSpec)
        if (w == 0 || h == 0) {
            super.onMeasure(widthMeasureSpec, heightMeasureSpec)
            return
        }
        var vw = w
        var vh = (w.toLong() * ah / aw).toInt()
        if (vh > h) {
            vh = h
            vw = (h.toLong() * aw / ah).toInt()
        }
        setMeasuredDimension(vw, vh)
    }
}
