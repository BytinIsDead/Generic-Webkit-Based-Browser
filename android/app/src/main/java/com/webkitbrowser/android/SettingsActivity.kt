package com.webkitbrowser.android

import android.content.Intent
import android.os.Bundle
import android.view.View
import android.widget.Button
import android.widget.CheckBox
import android.widget.EditText
import android.widget.LinearLayout
import android.widget.RadioGroup
import android.widget.TextView
import android.widget.Toast
import androidx.appcompat.app.AppCompatActivity
import com.google.android.material.materialswitch.MaterialSwitch

/**
 * Preferences: homepage, search engine, download location, privacy toggles, AutoFill profile,
 * Manifest V2 extensions (enable/disable, install bundled samples) and the shortcut editor.
 */
class SettingsActivity : AppCompatActivity() {
    private lateinit var repo: BrowserRepository
    private lateinit var extensionsContainer: LinearLayout

    private lateinit var homepageEdit: EditText
    private lateinit var searchEngineGroup: RadioGroup
    private lateinit var engineDuckDuckGo: android.widget.RadioButton
    private lateinit var engineGoogle: android.widget.RadioButton
    private lateinit var switchRestoreSession: MaterialSwitch
    private lateinit var switchBlockPopups: MaterialSwitch
    private lateinit var switchContentBlocker: MaterialSwitch
    private lateinit var switchExtensions: MaterialSwitch
    private lateinit var switchAutofill: MaterialSwitch
    private lateinit var switchDoNotTrack: MaterialSwitch
    private lateinit var afLabel: EditText
    private lateinit var afFullName: EditText
    private lateinit var afEmail: EditText
    private lateinit var afPhone: EditText
    private lateinit var afOrganization: EditText
    private lateinit var afAddressLine: EditText
    private lateinit var afCity: EditText
    private lateinit var afPostalCode: EditText
    private lateinit var afCountry: EditText

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        setContentView(R.layout.activity_settings)
        repo = (application as BrowserApplication).repository

        homepageEdit = findViewById(R.id.homepageEdit)
        searchEngineGroup = findViewById(R.id.searchEngineGroup)
        engineDuckDuckGo = findViewById(R.id.engineDuckDuckGo)
        engineGoogle = findViewById(R.id.engineGoogle)
        switchRestoreSession = findViewById(R.id.switchRestoreSession)
        switchBlockPopups = findViewById(R.id.switchBlockPopups)
        switchContentBlocker = findViewById(R.id.switchContentBlocker)
        switchExtensions = findViewById(R.id.switchExtensions)
        switchAutofill = findViewById(R.id.switchAutofill)
        switchDoNotTrack = findViewById(R.id.switchDoNotTrack)
        afLabel = findViewById(R.id.afLabel)
        afFullName = findViewById(R.id.afFullName)
        afEmail = findViewById(R.id.afEmail)
        afPhone = findViewById(R.id.afPhone)
        afOrganization = findViewById(R.id.afOrganization)
        afAddressLine = findViewById(R.id.afAddressLine)
        afCity = findViewById(R.id.afCity)
        afPostalCode = findViewById(R.id.afPostalCode)
        afCountry = findViewById(R.id.afCountry)
        extensionsContainer = findViewById(R.id.extensionsContainer)

        loadIntoViews()
        rebuildExtensionRows()

        switchExtensions.setOnCheckedChangeListener { _, _ -> rebuildExtensionRows() }

        findViewById<Button>(R.id.installSamplesButton).setOnClickListener {
            // The extension store lives in filesDir/extensions (see BrowserController).
            val store = com.webkitbrowser.android.extensions.ExtensionStore(
                java.io.File(filesDir, "extensions"), java.io.File(filesDir, "extensions-state.json")
            )
            val installed = store.installFromAssets(assets)
            rebuildExtensionRows()
            Toast.makeText(this, if (installed > 0) "Installed $installed sample extension(s)" else "Sample extensions are already installed", Toast.LENGTH_SHORT).show()
        }
        findViewById<Button>(R.id.shortcutsButton).setOnClickListener {
            startActivity(Intent(this, ShortcutsActivity::class.java))
        }
        findViewById<Button>(R.id.saveButton).setOnClickListener {
            saveFromViews()
            Toast.makeText(this, "Settings saved", Toast.LENGTH_SHORT).show()
        }
    }

    override fun onPause() {
        super.onPause()
        if (::homepageEdit.isInitialized) saveFromViews()
    }

    private fun loadIntoViews() {
        val s = repo.settings
        homepageEdit.setText(s.homepage)
        if (s.searchEngine == "google") engineGoogle.isChecked = true else engineDuckDuckGo.isChecked = true
        switchRestoreSession.isChecked = s.restoreSession
        switchBlockPopups.isChecked = s.blockPopups
        switchContentBlocker.isChecked = s.enableContentBlocker
        switchExtensions.isChecked = s.enableExtensions
        switchAutofill.isChecked = s.enableAutofill
        switchDoNotTrack.isChecked = s.sendDoNotTrack
        afLabel.setText(s.autofillLabel)
        afFullName.setText(s.autofillFullName)
        afEmail.setText(s.autofillEmail)
        afPhone.setText(s.autofillPhone)
        afOrganization.setText(s.autofillOrganization)
        afAddressLine.setText(s.autofillAddressLine)
        afCity.setText(s.autofillCity)
        afPostalCode.setText(s.autofillPostalCode)
        afCountry.setText(s.autofillCountry)
    }

    private fun saveFromViews() {
        val s = repo.settings
        s.homepage = homepageEdit.text.toString().trim().ifEmpty { UrlHelper.START_URL }
        s.searchEngine = if (searchEngineGroup.checkedRadioButtonId == R.id.engineGoogle) "google" else "duckduckgo"
        s.restoreSession = switchRestoreSession.isChecked
        s.blockPopups = switchBlockPopups.isChecked
        s.enableContentBlocker = switchContentBlocker.isChecked
        s.enableExtensions = switchExtensions.isChecked
        s.enableAutofill = switchAutofill.isChecked
        s.sendDoNotTrack = switchDoNotTrack.isChecked
        s.autofillLabel = afLabel.text.toString().trim()
        s.autofillFullName = afFullName.text.toString().trim()
        s.autofillEmail = afEmail.text.toString().trim()
        s.autofillPhone = afPhone.text.toString().trim()
        s.autofillOrganization = afOrganization.text.toString().trim()
        s.autofillAddressLine = afAddressLine.text.toString().trim()
        s.autofillCity = afCity.text.toString().trim()
        s.autofillPostalCode = afPostalCode.text.toString().trim()
        s.autofillCountry = afCountry.text.toString().trim()
        repo.saveSettings()
    }

    private fun rebuildExtensionRows() {
        extensionsContainer.removeAllViews()
        val store = com.webkitbrowser.android.extensions.ExtensionStore(
            java.io.File(filesDir, "extensions"), java.io.File(filesDir, "extensions-state.json")
        )
        if (store.list().isEmpty()) {
            val note = TextView(this)
            note.text = "No extensions installed. Tap \"Install Sample Extensions\" to install the bundled Manifest V2 samples (Reading Tint, Link Collector)."
            note.textSize = 13f
            extensionsContainer.addView(note)
            return
        }
        val enabled = switchExtensions.isChecked
        for (record in store.list()) {
            val row = LinearLayout(this)
            row.orientation = LinearLayout.HORIZONTAL
            row.setPadding(0, 8, 0, 8)
            val check = CheckBox(this)
            check.text = "${record.manifest.name} ${record.manifest.version}"
            check.isChecked = record.enabled
            check.isEnabled = enabled
            check.setOnCheckedChangeListener { _, checked ->
                store.setEnabled(record.id, checked)
            }
            row.addView(check, LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f))
            extensionsContainer.addView(row)
            val desc = TextView(this)
            desc.text = record.manifest.description.ifEmpty { "Manifest V2 extension" }
            desc.textSize = 12f
            desc.alpha = if (enabled) 0.7f else 0.4f
            extensionsContainer.addView(desc)
        }
    }
}
