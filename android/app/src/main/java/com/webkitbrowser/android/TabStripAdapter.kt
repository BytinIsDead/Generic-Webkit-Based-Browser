package com.webkitbrowser.android

import android.content.res.ColorStateList
import android.view.LayoutInflater
import android.view.View
import android.view.ViewGroup
import android.widget.ImageButton
import android.widget.ImageView
import android.widget.TextView
import androidx.recyclerview.widget.RecyclerView

/** Old Safari tab strip: close box on the left, favicon and title per tab. */
class TabStripAdapter(
    private val favicons: FaviconStore,
    private val onClick: (Int) -> Unit,
    private val onClose: (Int) -> Unit
) : RecyclerView.Adapter<TabStripAdapter.Holder>() {

    private var items: List<BrowserTab> = emptyList()
    private var activeId: Int = -1

    fun submit(tabs: List<BrowserTab>, active: Int) {
        items = tabs.toList()
        activeId = active
        notifyDataSetChanged()
    }

    class Holder(view: View) : RecyclerView.ViewHolder(view) {
        val favicon: ImageView = view.findViewById(R.id.tabFavicon)
        val title: TextView = view.findViewById(R.id.tabTitle)
        val close: ImageButton = view.findViewById(R.id.tabClose)
    }

    override fun onCreateViewHolder(parent: ViewGroup, viewType: Int): Holder {
        val view = LayoutInflater.from(parent.context).inflate(R.layout.item_tab, parent, false)
        return Holder(view)
    }

    override fun getItemCount(): Int = items.size

    override fun onBindViewHolder(holder: Holder, position: Int) {
        val tab = items[position]
        val selected = tab.id == activeId
        holder.itemView.isSelected = selected
        holder.title.text = tab.displayTitle()
        val ink = holder.itemView.context.getColor(if (selected) R.color.ios_top_ink else R.color.ios_icon)
        holder.title.setTextColor(ink)
        holder.close.imageTintList = ColorStateList.valueOf(ink)
        val bmp = if (tab.faviconKey.isNotEmpty()) favicons.loadCached(tab.faviconKey) else null
        if (bmp != null) holder.favicon.setImageBitmap(bmp) else holder.favicon.setImageResource(R.drawable.ic_globe)
        holder.itemView.setOnClickListener { onClick(tab.id) }
        holder.close.setOnClickListener { onClose(tab.id) }
    }
}
