package io.github.derek20la.hidefradio

import android.content.ActivityNotFoundException
import android.content.Intent
import android.content.SharedPreferences
import android.net.Uri
import android.os.Bundle
import android.text.InputType
import android.text.format.DateUtils
import android.text.format.Formatter
import android.util.TypedValue
import android.view.Gravity
import android.widget.EditText
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView
import android.widget.Toast
import androidx.activity.result.contract.ActivityResultContracts
import androidx.appcompat.app.AppCompatActivity
import androidx.core.content.pm.PackageInfoCompat
import androidx.core.view.ViewCompat
import androidx.core.view.WindowInsetsCompat
import androidx.core.view.accessibility.AccessibilityNodeInfoCompat
import androidx.preference.EditTextPreference
import androidx.preference.ListPreference
import androidx.preference.Preference
import androidx.preference.PreferenceFragmentCompat
import com.google.android.material.dialog.MaterialAlertDialogBuilder
import io.github.derek20la.hidefradio.databinding.ActivitySettingsBinding
import java.io.IOException
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale

/**
 * Milestone 9e step 2: the settings screen (opened with ⚙ on the main screen).
 *
 * Android's "preference" library does almost everything: it draws the list
 * from res/xml/settings.xml, shows the choices, and saves them. RadioService
 * listens for changes, so a new setting works right away, even while playing.
 *
 * 9f: an About section at the bottom (version, license, source code link,
 * open-source licenses; 14c: the privacy policy; build 7: "Getting started").
 * 13a step 2: a Storage section above it: "Clear saved data" (station logos,
 * remembered gains). Build 22: "Export favorites" / "Import favorites" there too.
 */
class SettingsActivity : AppCompatActivity() {

    // 9h: Theme changed -> redraw this screen in the new look. (Light <-> dark
    // AppCompat redraws by itself; dark gray <-> true black we do here.)
    // MainActivity notices by itself when you go back (onStart).
    // Build 30: Rotation changed -> turn this screen at once, so you see the choice work.
    private val themeListener = SharedPreferences.OnSharedPreferenceChangeListener { _, key ->
        if (key == Settings.KEY_THEME && !Settings.applyNightMode(this)) recreate()
        if (key == Settings.KEY_ROTATION) Settings.applyRotation(this)
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        Settings.applyNightMode(this)                     // 9h: light / dark
        super.onCreate(savedInstanceState)
        Settings.applyBlack(this)                         // 9h: true black
        Settings.applyRotation(this)                      // build 30: Settings -> Display -> Rotation
        val binding = ActivitySettingsBinding.inflate(layoutInflater)
        setContentView(binding.root)
        Settings.styleSystemBars(this)                    // 9h
        Settings.prefs(this).registerOnSharedPreferenceChangeListener(themeListener)

        // The toolbar at the top, with a ← back arrow.
        setSupportActionBar(binding.toolbar)
        supportActionBar?.setDisplayHomeAsUpEnabled(true)

        // Edge-to-edge (Android 15+): keep clear of the status and navigation bars.
        ViewCompat.setOnApplyWindowInsetsListener(binding.root) { view, insets ->
            val bars = insets.getInsets(
                WindowInsetsCompat.Type.systemBars() or WindowInsetsCompat.Type.displayCutout())
            view.setPadding(bars.left, bars.top, bars.right, bars.bottom)
            insets
        }

        // Put the settings list into the screen (only the first time - after
        // turning the phone, Android brings the old one back by itself).
        if (savedInstanceState == null) {
            supportFragmentManager.beginTransaction()
                .replace(R.id.settings_container, SettingsFragment())
                .commit()
        }
    }

    override fun onDestroy() {
        Settings.prefs(this).unregisterOnSharedPreferenceChangeListener(themeListener)
        super.onDestroy()
    }

    /** The ← arrow: back to the radio. */
    override fun onSupportNavigateUp(): Boolean {
        finish()
        return true
    }

    /** The list of settings itself (a "fragment" = a piece of a screen). */
    class SettingsFragment : PreferenceFragmentCompat() {

        // Build 22: Android's own file pickers ("Save to" / "Open"). The user chooses where the
        // file goes (Downloads, Google Drive, ...); the app gets access to that one file only, so
        // it needs no storage permission. Registered here, before the fragment starts (Android's
        // rule for these launchers).
        private val exportLauncher = registerForActivityResult(
            ActivityResultContracts.CreateDocument("text/plain")) { uri -> if (uri != null) exportTo(uri) }
        private val importLauncher = registerForActivityResult(
            ActivityResultContracts.OpenDocument()) { uri -> if (uri != null) importFrom(uri) }
        // 1.3 (build 34): Android's folder picker, for the recordings folder (Recordings in Recorder.kt).
        private val folderLauncher = registerForActivityResult(
            ActivityResultContracts.OpenDocumentTree()) { uri -> if (uri != null) folderChosen(uri) }

        override fun onCreatePreferences(savedInstanceState: Bundle?, rootKey: String?) {
            setPreferencesFromResource(R.xml.settings, rootKey)

            // Gain choices: "Auto (recommended)", "0.0 dB", "0.9 dB" ... "49.6 dB".
            // The saved value is "auto" or the gain in tenths of a dB ("197").
            findPreference<ListPreference>(Settings.KEY_GAIN)?.let { pref ->
                val names = listOf(getString(R.string.gain_auto)) +
                    Settings.GAIN_STEPS.map { String.format(Locale.US, "%.1f dB", it / 10.0) }
                val values = listOf("auto") + Settings.GAIN_STEPS.map { it.toString() }
                pref.entries = names.toTypedArray<CharSequence>()
                pref.entryValues = values.toTypedArray<CharSequence>()
            }

            // --- 1.2: Source ---
            // The server's address: a URL-style keyboard, one line, a hint of what to type.
            // 1.5.2: the server popup is our own (onDisplayPreferenceDialog -> serverPopup).
            // The port: digits only, 1 .. 65535 (anything else is refused, the old value stays).
            findPreference<EditTextPreference>(Settings.KEY_TCP_PORT)?.let { pref ->
                pref.setOnBindEditTextListener { edit ->
                    edit.inputType = InputType.TYPE_CLASS_NUMBER
                    edit.setSingleLine()
                }
                pref.setOnPreferenceChangeListener { _, value ->
                    (value as? String)?.trim()?.toIntOrNull()?.let { it in 1..65535 } == true
                }
            }

            // --- 1.3 (build 34): Recording ---
            // "Recordings folder" -> Android's folder picker (it starts in the folder chosen before).
            findPreference<Preference>(Settings.KEY_REC_FOLDER)?.setOnPreferenceClickListener {
                folderLauncher.launch(Recordings.folder(requireContext()))
                true
            }
            updateFolderSummary()

            // --- 13a step 2: Storage ---

            // "Clear saved data" → a list with check boxes: what to clear.
            findPreference<Preference>(KEY_CLEAR)?.setOnPreferenceClickListener {
                showClearDialog()
                true
            }
            updateClearSummary()

            // Build 22: "Export favorites" → the system's "Save to" screen, with a name ready.
            findPreference<Preference>(KEY_EXPORT)?.setOnPreferenceClickListener {
                if (Presets.load(requireContext()).isEmpty())
                    Toast.makeText(requireContext(), R.string.export_none, Toast.LENGTH_SHORT).show()
                else
                    exportLauncher.launch("HiDefRadio-favorites-${today()}.txt")
                true
            }
            // "Import favorites" → the system's "Open" screen (text files; "*/*" as well, because
            // some file managers and cloud drives don't say what a .txt file is).
            findPreference<Preference>(KEY_IMPORT)?.setOnPreferenceClickListener {
                importLauncher.launch(arrayOf("text/plain", "*/*"))
                true
            }
            updateFavoritesSummary()

            // --- 9f: About ---

            // "HiDef Radio / Version 1.0-beta1 (build 1) / Installed Oct 2, 8:15 PM"
            findPreference<Preference>(KEY_VERSION)?.summary = versionSummary()

            // Build 7: "Getting started" → the welcome card of the first start, again.
            findPreference<Preference>(KEY_WELCOME)?.setOnPreferenceClickListener {
                Welcome.show(requireContext())
                true
            }

            // "Free software (GNU GPL v3 or later)" → show the GPL.
            findPreference<Preference>(KEY_LICENSE)?.setOnPreferenceClickListener {
                showLicense(getString(R.string.about_license), "GPL-3.0.txt")
                true
            }

            // "Source code" → open the GitHub page in the web browser.
            // (Only when tapped - the app itself never goes on the internet.)
            findPreference<Preference>(KEY_SOURCE)?.setOnPreferenceClickListener {
                openSourcePage()
                true
            }

            // "Open-source licenses" → list of licenses → the chosen text.
            findPreference<Preference>(KEY_LICENSES)?.setOnPreferenceClickListener {
                showLicenseList()
                true
            }

            // 14c: "Privacy policy" → the short version in a dialog, with a button to the
            // full page. (Google Play asks for the policy inside the app as well.)
            findPreference<Preference>(KEY_PRIVACY)?.setOnPreferenceClickListener {
                showPrivacy()
                true
            }

            // 13b: "Station list / FCC data of 2026-10-01 ..." - how old the built-in list is.
            findPreference<Preference>(KEY_STATIONS)?.summary =
                getString(R.string.about_stations_summary, Stations.info(requireContext()))
        }

        /** Back on this screen: the numbers may have changed (a new logo arrived). */
        override fun onResume() {
            super.onResume()
            updateClearSummary()
            updateFavoritesSummary()
            updateFolderSummary()                 // 1.3: the folder may have been chosen on the main screen
        }

        /** 1.3: "Music/HiDef Radio - tap to choose another." or "Not chosen yet ..." */
        /**
         * 1.5.2: the rtl_tcp server popup - the server field as before (it takes "host:port" too:
         * the port goes to the port setting), and under it "Recent servers", the last ones that
         * connected (Settings.recentServers; build 94: always there, "None yet" when empty). Tap one = use it (saved,
         * popup closed - the radio uses it at the next Start). Touch and hold = remove it, no
         * question (it comes back the next time it connects). TalkBack: "Recent server, host:port",
         * double-tap to use, the "Remove" action (the touch-and-hold one, renamed).
         */
        // 1.5.2: the server's popup is serverPopup, INSTEAD of the standard one (build 93 opened both:
        // a click listener runs after the standard popup is already shown - this is where it's shown).
        override fun onDisplayPreferenceDialog(preference: Preference) {
            if (preference.key == Settings.KEY_TCP_HOST && preference is EditTextPreference) serverPopup(preference)
            else super.onDisplayPreferenceDialog(preference)
        }

        private fun serverPopup(hostPref: EditTextPreference) {
            val ctx = requireContext()
            val density = resources.displayMetrics.density
            fun dp(v: Int) = (v * density).toInt()
            val portPref = findPreference<EditTextPreference>(Settings.KEY_TCP_PORT)

            val column = LinearLayout(ctx).apply {
                orientation = LinearLayout.VERTICAL
                setPadding(dp(24), dp(8), dp(24), dp(8))
            }
            val edit = EditText(ctx).apply {
                inputType = InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_VARIATION_URI
                setSingleLine()
                hint = getString(R.string.setting_tcp_host_hint)
                setText(hostPref.text.orEmpty())
                setSelection(text.length)
            }
            column.addView(edit)

            val header = TextView(ctx).apply {
                text = getString(R.string.recent_servers)
                setTextAppearance(android.R.style.TextAppearance_Material_Body2)
                setPadding(0, dp(16), 0, 0)
                ViewCompat.setAccessibilityHeading(this, true)
            }
            val help = TextView(ctx).apply {
                text = getString(R.string.recent_servers_help)
                setTextAppearance(android.R.style.TextAppearance_Material_Caption)
                setPadding(0, dp(2), 0, dp(4))
                ViewCompat.setAccessibilityLiveRegion(this, ViewCompat.ACCESSIBILITY_LIVE_REGION_POLITE)
            }
            column.addView(header)
            column.addView(help)

            val dialog = MaterialAlertDialogBuilder(ctx)
                .setTitle(hostPref.title)
                .setView(ScrollView(ctx).apply { addView(column) })
                .setPositiveButton(android.R.string.ok) { _, _ -> useServer(hostPref, portPref, edit.text.toString()) }
                .setNegativeButton(android.R.string.cancel, null)
                .create()

            val ripple = TypedValue().also {
                ctx.theme.resolveAttribute(android.R.attr.selectableItemBackground, it, true)
            }.resourceId
            val recent = Settings.recentServers(ctx)
            // Build 94: always shown (Derek: a section that comes and goes is confusing) - empty, it
            // says how servers get there.
            fun showList() {
                val any = Settings.recentServers(ctx).isNotEmpty()
                help.text = getString(if (any) R.string.recent_servers_help else R.string.recent_servers_none)
            }
            for (entry in recent) {
                val row = TextView(ctx).apply {
                    text = entry
                    setTextAppearance(android.R.style.TextAppearance_Material_Subhead)
                    minHeight = dp(48)
                    gravity = Gravity.CENTER_VERTICAL
                    setBackgroundResource(ripple)
                    contentDescription = getString(R.string.recent_server_row, entry)
                }
                row.setOnClickListener {
                    useServer(hostPref, portPref, entry)
                    dialog.dismiss()
                }
                row.setOnLongClickListener {
                    Settings.removeRecentServer(ctx, entry)
                    column.removeView(row)
                    showList()
                    // said by TalkBack (a live region) and shown
                    help.text = getString(R.string.recent_server_removed, entry) + "\n" + help.text
                    true
                }
                ViewCompat.replaceAccessibilityAction(row, AccessibilityNodeInfoCompat.AccessibilityActionCompat.ACTION_CLICK,
                    getString(R.string.recent_server_use), null)
                ViewCompat.replaceAccessibilityAction(row, AccessibilityNodeInfoCompat.AccessibilityActionCompat.ACTION_LONG_CLICK,
                    getString(R.string.recent_server_remove), null)
                column.addView(row)
            }
            showList()
            dialog.show()
        }

        /** Saves "host", "host:port" or "[v6]:port" as the server (and its port, if one is given). */
        private fun useServer(hostPref: EditTextPreference, portPref: EditTextPreference?, text: String) {
            val (host, port) = Settings.splitServer(text)
            if (hostPref.callChangeListener(host)) hostPref.text = host
            if (port != null && portPref != null && portPref.callChangeListener(port.toString())) portPref.text = port.toString()
        }

        private fun updateFolderSummary() {
            val name = Recordings.folderName(requireContext())
            findPreference<Preference>(Settings.KEY_REC_FOLDER)?.summary =
                if (name == null) getString(R.string.setting_rec_folder_none)
                else getString(R.string.setting_rec_folder_summary, name)
        }

        /** 1.3: a folder came back from the picker - keep it (Android must allow it for good). */
        private fun folderChosen(uri: Uri) {
            val context = requireContext()
            if (Recordings.setFolder(context, uri)) {
                Toast.makeText(context, getString(R.string.rec_folder_set, Recordings.folderName(context) ?: ""),
                               Toast.LENGTH_SHORT).show()
            } else {
                Toast.makeText(context, R.string.rec_folder_refused, Toast.LENGTH_LONG).show()
            }
            updateFolderSummary()
        }

        /** Build 22: "Save your 12 favorites and their names to a file ..." */
        private fun updateFavoritesSummary() {
            val n = Presets.load(requireContext()).size
            findPreference<Preference>(KEY_EXPORT)?.summary =
                resources.getQuantityString(R.plurals.setting_export_summary, n, n)
        }

        /** "2026-10-24" - for the file's suggested name and its comment line. */
        private fun today(): String = SimpleDateFormat("yyyy-MM-dd", Locale.US).format(Date())

        /** Build 22: writes the favorites into the file the user picked. */
        private fun exportTo(uri: Uri) {
            val context = requireContext()
            val list = Presets.load(context)
            val text = Preset.exportText(list, today(), versionText())
            val ok = try {
                context.contentResolver.openOutputStream(uri, "wt")?.use { it.write(text.toByteArray(Charsets.UTF_8)) } != null
            } catch (e: Exception) {           // IOException, SecurityException (a drive that went away)
                false
            }
            val message = if (ok) resources.getQuantityString(R.plurals.export_done, list.size, list.size)
                          else getString(R.string.export_failed)
            Toast.makeText(context, message, Toast.LENGTH_LONG).show()
        }

        /**
         * Build 22: reads a favorites file and asks what to do with it: add the ones you don't
         * have yet (your list stays as it is), or replace your list with the file's. With no
         * favorites yet, the file's are simply added. Never more than 1 MB is read (a favorites
         * file is a few kB; anything bigger is the wrong file).
         */
        private fun importFrom(uri: Uri) {
            val context = requireContext()
            val text = try {
                context.contentResolver.openInputStream(uri)?.use { input ->
                    val bytes = input.readBytes(MAX_IMPORT_BYTES + 1)
                    if (bytes.size > MAX_IMPORT_BYTES) null else String(bytes, Charsets.UTF_8)
                }
            } catch (e: Exception) {
                null
            }
            val incoming = text?.let { Preset.importText(it) }
            if (incoming == null || incoming.isEmpty()) {
                Toast.makeText(context, if (text == null) R.string.import_failed else R.string.import_none,
                               Toast.LENGTH_LONG).show()
                return
            }
            val current = Presets.load(context)
            val newOnes = Preset.merge(current, incoming).size - current.size
            if (current.isEmpty()) { finishImport(Presets.addNew(context, incoming)); return }
            MaterialAlertDialogBuilder(context)
                .setTitle(R.string.import_title)
                .setMessage(resources.getQuantityString(R.plurals.import_message, incoming.size, incoming.size, newOnes, current.size))
                .setPositiveButton(R.string.import_add) { _, _ -> finishImport(Presets.addNew(context, incoming)) }
                .setNeutralButton(R.string.import_replace) { _, _ ->
                    Presets.replaceAll(context, incoming)
                    finishImport(incoming.size, R.plurals.import_replaced)
                }
                .setNegativeButton(android.R.string.cancel, null)
                .show()
        }

        private fun finishImport(count: Int, message: Int = R.plurals.import_done) {
            Toast.makeText(requireContext(), resources.getQuantityString(message, count, count),
                           Toast.LENGTH_LONG).show()
            updateFavoritesSummary()
        }

        /** "1.1-beta1 (build 22)" for the file's comment line. */
        @Suppress("DEPRECATION")
        private fun versionText(): String {
            val context = requireContext()
            val info = context.packageManager.getPackageInfo(context.packageName, 0)
            return "${info.versionName ?: "?"} (build ${PackageInfoCompat.getLongVersionCode(info)})"
        }

        /** InputStream.readBytes(limit) does not exist; reads at most [limit] bytes. */
        private fun java.io.InputStream.readBytes(limit: Int): ByteArray {
            val out = java.io.ByteArrayOutputStream()
            val buf = ByteArray(8192)
            while (out.size() < limit) {
                val n = read(buf, 0, minOf(buf.size, limit - out.size()))
                if (n < 0) break
                out.write(buf, 0, n)
            }
            return out.toByteArray()
        }

        /** "14 station logos (212 kB), tuner gain remembered for 23 stations. ..." */
        private fun updateClearSummary() {
            val context = requireContext()
            findPreference<Preference>(KEY_CLEAR)?.summary = getString(
                R.string.setting_clear_summary,
                LogoCache.count(context), fileSize(LogoCache.bytes(context)), GainMemory.count(context))
        }

        /** 217_000 -> "212 kB" (Android's own wording). */
        private fun fileSize(bytes: Long): String =
            Formatter.formatShortFileSize(requireContext(), bytes)

        /**
         * 13a step 2: what should be cleared? Logos are ticked already (that's the
         * usual reason to come here: a wrong or broken logo that stuck); the gains
         * are not. Presets, your names and the settings are never touched.
         */
        private fun showClearDialog() {
            val context = requireContext()
            val items = arrayOf<CharSequence>(
                getString(R.string.clear_logos, LogoCache.count(context), fileSize(LogoCache.bytes(context))),
                getString(R.string.clear_gains, GainMemory.count(context)),
            )
            val ticked = booleanArrayOf(true, false)
            MaterialAlertDialogBuilder(context)
                .setTitle(R.string.setting_clear)
                .setMultiChoiceItems(items, ticked) { _, which, isChecked -> ticked[which] = isChecked }
                .setPositiveButton(R.string.clear_button) { _, _ ->
                    if (ticked[0]) LogoCache.clear(context)
                    if (ticked[1]) GainMemory.clear(context)
                    val message = if (ticked[0] || ticked[1]) R.string.clear_done else R.string.clear_nothing
                    Toast.makeText(context, message, Toast.LENGTH_SHORT).show()
                    updateClearSummary()
                }
                .setNegativeButton(android.R.string.cancel, null)
                .show()
        }

        /**
         * Which build is this? Two lines for the About row:
         *   "Version 1.0-beta1 (build 1)"  - versionName and versionCode from app/build.gradle.kts
         *                                    (the dev build's name ends in "-dev")
         *   "Installed Oct 2, 8:15 PM"     - when THIS build was put on the phone (14b: so a
         *                                    screenshot shows which build it came from)
         */
        @Suppress("DEPRECATION")   // the newer call needs Android 13; this one works everywhere
        private fun versionSummary(): String {
            val context = requireContext()
            val info = context.packageManager.getPackageInfo(context.packageName, 0)
            val build = PackageInfoCompat.getLongVersionCode(info)
            val installed = DateUtils.formatDateTime(
                context, info.lastUpdateTime,
                DateUtils.FORMAT_SHOW_DATE or DateUtils.FORMAT_SHOW_TIME or DateUtils.FORMAT_ABBREV_MONTH)
            return getString(R.string.about_version, info.versionName ?: "?", build) + "\n" +
                   getString(R.string.about_installed, installed)
        }

        private fun openSourcePage() = openWebPage(getString(R.string.source_url))

        /**
         * Hands [url] to the phone's web browser. The app itself still never goes on the
         * internet (it has no permission to) - the browser is another app.
         */
        private fun openWebPage(url: String) {
            val intent = Intent(Intent.ACTION_VIEW, Uri.parse(url))
            try {
                startActivity(intent)
            } catch (e: ActivityNotFoundException) {
                Toast.makeText(requireContext(), R.string.no_browser, Toast.LENGTH_SHORT).show()
            }
        }

        /**
         * 14c: the privacy policy in short - readable without a network, because the text is
         * part of the app. "Open the web page" shows the full policy in the browser.
         */
        private fun showPrivacy() {
            MaterialAlertDialogBuilder(requireContext())
                .setTitle(R.string.about_privacy)
                .setMessage(getString(R.string.about_privacy_text, getString(R.string.privacy_url_short)))
                .setPositiveButton(R.string.about_privacy_open) { _, _ ->
                    openWebPage(getString(R.string.privacy_url))
                }
                .setNegativeButton(R.string.close, null)
                .show()
        }

        /** A dialog listing the licenses (names and files come from strings.xml). */
        private fun showLicenseList() {
            val names = resources.getStringArray(R.array.license_names)
            val files = resources.getStringArray(R.array.license_files)
            MaterialAlertDialogBuilder(requireContext())
                .setTitle(R.string.about_licenses)
                .setItems(names) { _, which -> showLicense(names[which], files[which]) }
                .setNegativeButton(R.string.close, null)
                .show()
        }

        /**
         * Shows a text file from app/src/main/assets/licenses/ in a scrolling
         * dialog. License texts get their lines joined (LicenseText.unwrap) so
         * they fit the phone's width; our own NOTICES.txt is already written
         * that way and is shown as it is.
         */
        private fun showLicense(title: String, file: String) {
            val context = requireContext()
            val raw = try {
                context.assets.open("licenses/$file").bufferedReader().use { it.readText() }
            } catch (e: IOException) {
                "($file is missing)"
            }
            val text = if (file == "NOTICES.txt") raw else LicenseText.unwrap(raw)

            val padding = (20 * resources.displayMetrics.density).toInt()   // 20 dp
            val textView = TextView(context).apply {
                this.text = text
                textSize = 13f               // sp - a bit smaller than normal
                setTextIsSelectable(true)    // long-press to copy
                setPadding(padding, padding / 2, padding, 0)
            }
            MaterialAlertDialogBuilder(context)
                .setTitle(title)
                .setView(ScrollView(context).apply { addView(textView) })
                .setPositiveButton(R.string.close, null)
                .show()
        }
    }

    companion object {
        // Keys of the Storage and About entries in res/xml/settings.xml
        const val KEY_CLEAR = "clear_data"              // 13a step 2
        const val KEY_EXPORT = "export_favorites"       // build 22
        const val KEY_IMPORT = "import_favorites"       // build 22
        const val MAX_IMPORT_BYTES = 1_000_000          // build 22: a favorites file is a few kB
        const val KEY_VERSION = "about_version"
        const val KEY_WELCOME = "about_welcome"         // build 7
        const val KEY_LICENSE = "about_license"
        const val KEY_SOURCE = "about_source"
        const val KEY_LICENSES = "about_licenses"
        const val KEY_PRIVACY = "about_privacy"         // 14c
        const val KEY_STATIONS = "about_stations"       // 13b
    }
}
