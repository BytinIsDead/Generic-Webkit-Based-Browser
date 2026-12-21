package com.webkitbrowser.android

import android.os.Bundle
import android.view.LayoutInflater
import android.view.View
import android.view.ViewGroup
import android.widget.EditText
import android.widget.ImageButton
import android.widget.ImageView
import android.widget.TextView
import androidx.appcompat.app.AlertDialog
import androidx.appcompat.app.AppCompatActivity
import androidx.core.widget.doAfterTextChanged
import androidx.recyclerview.widget.LinearLayoutManager
import androidx.recyclerview.widget.RecyclerView
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale

/** Searchable history viewer. Tapping an entry returns its URL to MainActivity. */
class HistoryActivity : AppCompatActivity() {
    private lateinit var repo: BrowserRepository
    private lateinit var favicons: FaviconStore
    private lateinit var adapter: HistoryAdapter
    private lateinit var emptyView: TextView

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        setContentView(R.layout.activity_history)
        val app = application as BrowserApplication
        repo = app.repository
        favicons = FaviconStore(applicationContext)

        val list = findViewById<RecyclerView>(R.id.list)
        emptyView = findViewById(R.id.emptyView)
        val searchEdit = findViewById<EditText>(R.id.searchEdit)
        adapter = HistoryAdapter(favicons) { entry ->
            setResult(RESULT_OK, intent.putExtra(MainActivity.EXTRA_RESULT_URL, entry.url))
            finish()
        }
        list.layoutManager = LinearLayoutManager(this)
        list.adapter = adapter

        searchEdit.doAfterTextChanged { text ->
            adapter.submit(repo.searchHistory(text?.toString() ?: ""))
            updateEmpty()
        }
        findViewById<ImageButton>(R.id.clearButton).setOnClickListener {
            AlertDialog.Builder(this)
                .setTitle("Clear History")
                .setMessage("Remove all history entries?")
                .setPositiveButton("Clear") { _, _ ->
                    repo.clearHistory()
                    adapter.submit(emptyList())
                    updateEmpty()
                }
                .setNegativeButton("Cancel", null)
                .show()
        }
        adapter.submit(repo.searchHistory(""))
        updateEmpty()
    }

    private fun updateEmpty() {
        emptyView.visibility = if (adapter.itemCount == 0) View.VISIBLE else View.GONE
    }
}

class HistoryAdapter(
    private val favicons: FaviconStore,
    private val onClick: (HistoryEntry) -> Unit
) : RecyclerView.Adapter<HistoryAdapter.Holder>() {
    private var items: List<HistoryEntry> = emptyList()
    private val format = SimpleDateFormat("MMM d, HH:mm", Locale.getDefault())

    fun submit(entries: List<HistoryEntry>) {
        items = entries
        notifyDataSetChanged()
    }

    class Holder(view: View) : RecyclerView.ViewHolder(view) {
        val favicon: ImageView = view.findViewById(R.id.favicon)
        val title: TextView = view.findViewById(R.id.title)
        val url: TextView = view.findViewById(R.id.url)
        val time: TextView = view.findViewById(R.id.time)
    }

    override fun onCreateViewHolder(parent: ViewGroup, viewType: Int): Holder =
        Holder(LayoutInflater.from(parent.context).inflate(R.layout.item_history, parent, false))

    override fun getItemCount(): Int = items.size

    override fun onBindViewHolder(holder: Holder, position: Int) {
        val entry = items[position]
        holder.title.text = entry.title.ifBlank { entry.url }
        holder.url.text = UrlHelper.displayUrl(entry.url)
        holder.time.text = format.format(Date(entry.visitedAt))
        val bmp = favicons.loadCached(favicons.keyForHost(entry.url))
        if (bmp != null) holder.favicon.setImageBitmap(bmp) else holder.favicon.setImageResource(R.drawable.ic_globe)
        holder.itemView.setOnClickListener { onClick(entry) }
    }
}
