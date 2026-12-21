package com.webkitbrowser.android

import android.os.Bundle
import android.view.KeyEvent
import android.view.LayoutInflater
import android.view.View
import android.view.ViewGroup
import android.widget.Button
import android.widget.TextView
import androidx.appcompat.app.AlertDialog
import androidx.appcompat.app.AppCompatActivity
import androidx.recyclerview.widget.LinearLayoutManager
import androidx.recyclerview.widget.RecyclerView

/**
 * Remappable keyboard shortcuts. Tap an action, then press the new key combination on a hardware
 * keyboard. Bindings are stored in settings.json and are dispatched by MainActivity.dispatchKeyEvent.
 */
class ShortcutsActivity : AppCompatActivity() {
    private lateinit var repo: BrowserRepository
    private lateinit var adapter: ShortcutsAdapter

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        setContentView(R.layout.activity_shortcuts)
        repo = (application as BrowserApplication).repository
        val list = findViewById<RecyclerView>(R.id.list)
        adapter = ShortcutsAdapter { action, label -> captureShortcut(action, label) }
        list.layoutManager = LinearLayoutManager(this)
        list.adapter = adapter
        findViewById<Button>(R.id.resetButton).setOnClickListener {
            repo.settings.shortcuts.clear()
            UrlHelper.defaultShortcuts.forEach { (k, v) -> repo.settings.shortcuts[k] = v }
            repo.saveSettings()
            refresh()
        }
        refresh()
    }

    private fun refresh() {
        adapter.submit(UrlHelper.shortcutActions.map { (id, label) -> label to UrlHelper.formatShortcutForDisplay(repo.settings.shortcutFor(id)) })
    }

    private fun captureShortcut(action: String, label: String) {
        val dialog = AlertDialog.Builder(this)
            .setTitle(label)
            .setMessage("Press the new key combination (with Ctrl, Alt or Meta). Back dismisses.")
            .setNegativeButton("Cancel", null)
            .create()
        dialog.setOnKeyListener { _, keyCode, event ->
            if (keyCode == KeyEvent.KEYCODE_BACK) {
                dialog.dismiss()
                return@setOnKeyListener true
            }
            if (event.action != KeyEvent.ACTION_DOWN) return@setOnKeyListener true
            val token = UrlHelper.keyTokenFor(event)
            if (token == null) return@setOnKeyListener true
            val ctrl = event.isCtrlPressed
            val alt = event.isAltPressed
            val shift = event.isShiftPressed
            val meta = event.isMetaPressed
            if (!ctrl && !alt && !meta) {
                dialog.setMessage("Add Ctrl, Alt or Meta to the combination.")
                return@setOnKeyListener true
            }
            val spec = UrlHelper.portableSpec(token, ctrl, alt, shift, meta)
            // Remove the same binding from other actions so each combination has one action.
            for ((otherId, _) in UrlHelper.shortcutActions) {
                if (otherId != action && repo.settings.shortcutFor(otherId) == spec) {
                    repo.settings.shortcuts[otherId] = ""
                }
            }
            repo.settings.shortcuts[action] = spec
            repo.saveSettings()
            refresh()
            dialog.dismiss()
            true
        }
        dialog.show()
    }
}

class ShortcutsAdapter(private val onClick: (String, String) -> Unit) : RecyclerView.Adapter<ShortcutsAdapter.Holder>() {
    private var items: List<Pair<String, String>> = emptyList() // action label, display binding

    fun submit(rows: List<Pair<String, String>>) {
        items = rows
        notifyDataSetChanged()
    }

    class Holder(view: View) : RecyclerView.ViewHolder(view) {
        val label: TextView = view.findViewById(R.id.label)
        val binding: TextView = view.findViewById(R.id.binding)
    }

    override fun onCreateViewHolder(parent: ViewGroup, viewType: Int): Holder =
        Holder(LayoutInflater.from(parent.context).inflate(R.layout.item_shortcut, parent, false))

    override fun getItemCount(): Int = items.size

    override fun onBindViewHolder(holder: Holder, position: Int) {
        val (label, binding) = items[position]
        holder.label.text = label
        holder.binding.text = binding.ifEmpty { "—" }
        holder.itemView.setOnClickListener {
            // Find the action id by label.
            val action = UrlHelper.shortcutActions.firstOrNull { it.second == label }?.first ?: return@setOnClickListener
            onClick(action, label)
        }
    }
}
