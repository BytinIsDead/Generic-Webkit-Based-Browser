package com.webkitbrowser.android

import android.os.Bundle
import android.view.LayoutInflater
import android.view.View
import android.view.ViewGroup
import android.widget.ArrayAdapter
import android.widget.Button
import android.widget.EditText
import android.widget.ImageButton
import android.widget.ImageView
import android.widget.Spinner
import android.widget.TextView
import android.widget.Toast
import androidx.appcompat.app.AlertDialog
import androidx.appcompat.app.AppCompatActivity
import androidx.recyclerview.widget.LinearLayoutManager
import androidx.recyclerview.widget.RecyclerView

/** Bookmark manager with folders and the reading list. Tapping an item opens it in a new tab. */
class BookmarksActivity : AppCompatActivity() {
    private lateinit var repo: BrowserRepository
    private lateinit var favicons: FaviconStore
    private lateinit var adapter: BookmarksAdapter
    private lateinit var emptyView: TextView
    private lateinit var folderSpinner: Spinner
    private lateinit var folderRow: View
    private lateinit var segmentBookmarks: Button
    private lateinit var segmentReading: Button

    private var readingMode = false
    private var folderIds: MutableList<String> = mutableListOf()
    private var folderLabels: MutableList<String> = mutableListOf()

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        setContentView(R.layout.activity_bookmarks)
        val app = application as BrowserApplication
        repo = app.repository
        favicons = FaviconStore(applicationContext)
        readingMode = intent.getBooleanExtra(EXTRA_START_READING, false)

        emptyView = findViewById(R.id.emptyView)
        folderSpinner = findViewById(R.id.folderSpinner)
        folderRow = findViewById(R.id.folderRow)
        segmentBookmarks = findViewById(R.id.segmentBookmarks)
        segmentReading = findViewById(R.id.segmentReading)

        val list = findViewById<RecyclerView>(R.id.list)
        adapter = BookmarksAdapter(
            favicons,
            onClick = { url ->
                setResult(RESULT_OK, intent.putExtra(MainActivity.EXTRA_RESULT_URL, url))
                finish()
            },
            onDelete = { kind, id ->
                if (kind == "bookmark") repo.removeBookmark(id) else repo.removeReadingItem(id)
                refresh()
            }
        )
        list.layoutManager = LinearLayoutManager(this)
        list.adapter = adapter

        segmentBookmarks.setOnClickListener { readingMode = false; refresh() }
        segmentReading.setOnClickListener { readingMode = true; refresh() }
        findViewById<Button>(R.id.newFolderButton).setOnClickListener { promptNewFolder() }

        folderSpinner.onItemSelectedListener = object : android.widget.AdapterView.OnItemSelectedListener {
            override fun onItemSelected(parent: android.widget.AdapterView<*>?, view: View?, position: Int, id: Long) {
                refresh()
            }

            override fun onNothingSelected(parent: android.widget.AdapterView<*>?) {
            }
        }
        rebuildFolders()
        refresh()
    }

    private fun rebuildFolders() {
        folderIds = mutableListOf("bar")
        folderLabels = mutableListOf("Bookmarks Bar")
        for ((folder, depth) in repo.childFolders("bar")) {
            folderIds.add(folder.id)
            folderLabels.add("  ".repeat(depth + 1) + folder.title)
        }
        val spinnerAdapter = ArrayAdapter(this, android.R.layout.simple_spinner_item, folderLabels)
        spinnerAdapter.setDropDownViewResource(android.R.layout.simple_spinner_dropdown_item)
        folderSpinner.adapter = spinnerAdapter
    }

    private fun selectedFolderId(): String {
        val pos = folderSpinner.selectedItemPosition
        return folderIds.getOrNull(pos) ?: "bar"
    }

    private fun refresh() {
        segmentBookmarks.alpha = if (readingMode) 0.5f else 1f
        segmentReading.alpha = if (readingMode) 1f else 0.5f
        folderRow.visibility = if (readingMode) View.GONE else View.VISIBLE
        if (readingMode) {
            val items = repo.readingList.map { r ->
                BookmarksAdapter.Row("reading", r.id, r.title, UrlHelper.displayUrl(r.url), r.url, r.read)
            }
            adapter.submit(items)
        } else {
            val items = repo.bookmarksInFolder(selectedFolderId()).map { b ->
                BookmarksAdapter.Row("bookmark", b.id, b.title, UrlHelper.displayUrl(b.url), b.url, false)
            }
            adapter.submit(items)
        }
        emptyView.visibility = if (adapter.itemCount == 0) View.VISIBLE else View.GONE
    }

    private fun promptNewFolder() {
        val input = EditText(this)
        input.hint = "Folder name"
        AlertDialog.Builder(this)
            .setTitle("New Folder")
            .setView(input)
            .setPositiveButton("Create") { _, _ ->
                val title = input.text.toString().trim()
                if (title.isEmpty()) return@setPositiveButton
                repo.addFolder(title, "bar")
                rebuildFolders()
                folderSpinner.setSelection(folderIds.size - 1)
                refresh()
            }
            .setNegativeButton("Cancel", null)
            .show()
    }

    companion object {
        const val EXTRA_START_READING = "startReading"
    }
}

class BookmarksAdapter(
    private val favicons: FaviconStore,
    private val onClick: (String) -> Unit,
    private val onDelete: (String, String) -> Unit
) : RecyclerView.Adapter<BookmarksAdapter.Holder>() {

    data class Row(val kind: String, val id: String, val title: String, val subtitle: String, val url: String, val read: Boolean)

    private var items: List<Row> = emptyList()

    fun submit(rows: List<Row>) {
        items = rows
        notifyDataSetChanged()
    }

    class Holder(view: View) : RecyclerView.ViewHolder(view) {
        val favicon: ImageView = view.findViewById(R.id.favicon)
        val title: TextView = view.findViewById(R.id.title)
        val url: TextView = view.findViewById(R.id.url)
        val delete: ImageButton = view.findViewById(R.id.deleteButton)
    }

    override fun onCreateViewHolder(parent: ViewGroup, viewType: Int): Holder =
        Holder(LayoutInflater.from(parent.context).inflate(R.layout.item_bookmark, parent, false))

    override fun getItemCount(): Int = items.size

    override fun onBindViewHolder(holder: Holder, position: Int) {
        val row = items[position]
        holder.title.text = row.title
        holder.url.text = row.subtitle
        holder.title.alpha = if (row.read) 0.55f else 1f
        val bmp = favicons.loadCached(favicons.keyForHost(row.url))
        if (bmp != null) holder.favicon.setImageBitmap(bmp) else holder.favicon.setImageResource(R.drawable.ic_globe)
        holder.itemView.setOnClickListener { onClick(row.url) }
        holder.delete.setOnClickListener { onDelete(row.kind, row.id) }
    }
}
