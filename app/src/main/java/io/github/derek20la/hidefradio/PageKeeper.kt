package io.github.derek20la.hidefradio

import android.view.View
import android.view.ViewGroup
import android.widget.ScrollView
import android.widget.TextView

/**
 * Keeps the main page still while the app rewrites it.
 *
 * The page changes its length all the time: starting, stopping and tuning add and remove lines (the
 * song, the details, the debug text). Android's ScrollView only remembers "so many pixels from the
 * top", so whatever you were looking at moved; and when the page got shorter than that for a moment,
 * the ScrollView pulled the view up and left it there. Three rules put that right:
 *
 *  1. While the radio is on, the page never gets shorter than what you have scrolled to, and the
 *     debug text keeps its height while a retune empties it for a moment.
 *  2. Scrolled past the station name, the part you are looking at (the details, the debug text)
 *     stays where it is on the screen when lines come and go above it.
 *  3. Only during a gain sweep: scrolled to the very bottom, you stay at the bottom.
 *
 * Call [beforeChange] before changing the views. The correction is made inside the layout pass that
 * follows, so nothing is drawn in the wrong place first.
 *
 * @param scroll  the ScrollView; its only child is the page
 * @param above   rule 2 starts once this view has scrolled out at the top (null = at once)
 * @param anchors the parts to hold on to, top to bottom; those not directly on this page are ignored
 * @param text    the debug text
 */
class PageKeeper(
    private val scroll: ScrollView,
    private val above: View?,
    anchors: List<View>,
    private val text: TextView,
) {
    private val page: View = (scroll as ViewGroup).getChildAt(0)
    private val anchors = anchors.filter { it.parent === page }

    private var anchor: View? = null        // what rule 2 holds on to now, and where it was
    private var anchorTop = 0
    private var toBottom = false            // rule 3

    init {
        // Called while the ScrollView lays out its page: the new positions are known, nothing is drawn yet.
        page.addOnLayoutChangeListener { _, _, _, _, _, _, _, _, _ -> correct() }
    }

    /** [running]: the radio is on. [sweeping]: a gain sweep is running. */
    fun beforeChange(running: Boolean, sweeping: Boolean) {
        val y = scroll.scrollY
        // Rule 1.
        setPageMin(if (running && y > 0) y + scroll.height - scroll.paddingTop - scroll.paddingBottom else 0)
        setTextMin(if (running && text.visibility == View.VISIBLE) maxOf(text.minHeight, text.height) else 0)
        // Rule 2.
        anchor = if (y > (above?.bottom ?: 0))
            anchors.firstOrNull { it.visibility == View.VISIBLE && it.bottom > y } else null
        anchorTop = anchor?.top ?: 0
        // Rule 3.
        toBottom = sweeping && !scroll.canScrollVertically(1)
    }

    /** You closed the details or the debug text yourself: the page may get shorter now. */
    fun letShrink() {
        setPageMin(0)
        setTextMin(0)
    }

    private fun correct() {
        if (toBottom) {
            scroll.scrollTo(scroll.scrollX, page.height)        // the ScrollView stops at its end
            return
        }
        val a = anchor ?: return
        if (a.visibility != View.VISIBLE) return
        val moved = a.top - anchorTop
        anchorTop = a.top
        if (moved != 0) scroll.scrollBy(0, moved)
    }

    // Only when it changes: each of these asks for a new layout.
    private fun setPageMin(px: Int) { if (page.minimumHeight != px) page.minimumHeight = px }
    private fun setTextMin(px: Int) { if (maxOf(text.minHeight, 0) != px) text.minHeight = px }
}
