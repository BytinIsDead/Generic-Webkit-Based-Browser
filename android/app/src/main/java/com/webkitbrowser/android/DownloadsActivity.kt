package com.webkitbrowser.android

import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.view.LayoutInflater
import android.view.View
import android.view.ViewGroup
import android.widget.ProgressBar
import android.widget.TextView
import androidx.appcompat.app.AppCompatActivity
import androidx.recyclerview.widget.LinearLayoutManager
import androidx.recyclerview.widget.RecyclerView

/** Download manager: lists downloads with live progress and the saved location. */
class DownloadsActivity : AppCompatActivity() {
    private lateinit var repo: BrowserRepository
    private lateinit var adapter: DownloadsAdapter
    private lateinit var emptyView: TextView
    private val handler = Handler(Looper.getMainLooper())
    private val poll = object : Runnable {
        override fun run() {
            val snapshot = synchronized(repo) { repo.downloads.toList() }
            adapter.submit(snapshot)
            emptyView.visibility = if (snapshot.isEmpty()) View.VISIBLE else View.GONE
            if (snapshot.any { it.status == "downloading" }) handler.postDelayed(this, 400)
        }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        setContentView(R.layout.activity_downloads)
        repo = (application as BrowserApplication).repository
        emptyView = findViewById(R.id.emptyView)
        val list = findViewById<RecyclerView>(R.id.list)
        adapter = DownloadsAdapter()
        list.layoutManager = LinearLayoutManager(this)
        list.adapter = adapter
    }

    override fun onResume() {
        super.onResume()
        handler.removeCallbacks(poll)
        handler.post(poll)
    }

    override fun onPause() {
        super.onPause()
        handler.removeCallbacks(poll)
    }
}

class DownloadsAdapter : RecyclerView.Adapter<DownloadsAdapter.Holder>() {
    private var items: List<DownloadEntry> = emptyList()

    fun submit(entries: List<DownloadEntry>) {
        items = entries
        notifyDataSetChanged()
    }

    class Holder(view: View) : RecyclerView.ViewHolder(view) {
        val filename: TextView = view.findViewById(R.id.filename)
        val status: TextView = view.findViewById(R.id.status)
        val progress: ProgressBar = view.findViewById(R.id.progress)
    }

    override fun onCreateViewHolder(parent: ViewGroup, viewType: Int): Holder =
        Holder(LayoutInflater.from(parent.context).inflate(R.layout.item_download, parent, false))

    override fun getItemCount(): Int = items.size

    override fun onBindViewHolder(holder: Holder, position: Int) {
        val d = items[position]
        holder.filename.text = d.filename.ifEmpty { UrlHelper.filenameFromUrl(d.url) }
        when (d.status) {
            "completed" -> {
                holder.status.text = "Completed · ${d.path.ifEmpty { "Download" }}"
                holder.progress.progress = 100
                holder.progress.visibility = View.VISIBLE
            }
            "failed" -> {
                holder.status.text = "Failed · ${d.error.ifEmpty { "Unknown error" }}"
                holder.progress.visibility = View.GONE
            }
            else -> {
                val pct = d.progressPercent
                holder.status.text = if (d.totalBytes > 0) {
                    "Downloading… $pct% · ${formatBytes(d.receivedBytes)} of ${formatBytes(d.totalBytes)}"
                } else {
                    "Downloading… ${formatBytes(d.receivedBytes)}"
                }
                holder.progress.progress = pct
                holder.progress.visibility = View.VISIBLE
            }
        }
    }

    private fun formatBytes(bytes: Long): String {
        if (bytes < 1024) return "$bytes B"
        val units = arrayOf("KB", "MB", "GB")
        var value = bytes.toDouble() / 1024.0
        var unit = 0
        while (value >= 1024.0 && unit < units.size - 1) {
            value /= 1024.0
            unit++
        }
        return String.format("%.1f %s", value, units[unit])
    }
}
