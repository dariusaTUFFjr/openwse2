package org.wse2.android

import android.content.Context
import android.content.res.Configuration
import android.os.LocaleList
import androidx.annotation.StringRes
import java.io.File
import java.util.Locale

/**
 * Per-app language selection without AppCompat.
 *
 * The selected BCP-47 tag (empty string = system default) is stored in SharedPreferences and
 * mirrored to a small file under `filesDir` so the `:recomp` process (`RecompGameActivity`)
 * always observes a fresh change immediately without cross-process SharedPreferences caching.
 */
object AppLanguage {
    private const val PREFS_NAME = "wse2_app_language"
    private const val KEY_TAG = "language_tag"
    private const val MIRROR_FILE = "app_language.txt"

    data class Option(
        val tag: String,
        /** Native display name, or `null` for System default (resolved from `R.string.app_language_system`). */
        val nativeLabel: String?
    )

    // Picker order: System default, English, Russian second, then Simplified Chinese, Spanish,
    // Brazilian Portuguese, German, Japanese, Arabic.
    val OPTIONS: List<Option> = listOf(
        Option("", null),
        Option("en", "English"),
        Option("ru", "Русский"),
        Option("zh-CN", "简体中文"),
        Option("es", "Español"),
        Option("pt-BR", "Português (Brasil)"),
        Option("de", "Deutsch"),
        Option("ja", "日本語"),
        Option("ar", "العربية")
    )

    private val SUPPORTED_TAGS: Set<String> = OPTIONS.map { it.tag }.toSet()

    // getString() runs several times a second (the translation progress poll, its notification),
    // so it must not read the mirror file and build a configuration context each time. The tag
    // and the wrapped application context are cached per process; setTag() and wrap() refresh
    // them (wrap() runs in attachBaseContext, so each new activity re-reads the file and a
    // :recomp process picks up a choice made in the launcher).
    private class Cached(val tag: String, val context: Context)
    @Volatile private var cached: Cached? = null

    private fun cachedFor(context: Context): Cached {
        cached?.let { return it }
        val tag = getTag(context)
        return remember(context, tag)
    }

    private fun remember(context: Context, tag: String): Cached {
        val app = context.applicationContext ?: context
        val c = Cached(tag, localized(app, tag))
        cached = c
        return c
    }

    private fun localized(context: Context, tag: String): Context {
        if (tag.isEmpty()) return context
        val config = Configuration(context.resources.configuration)
        config.setLocales(LocaleList(Locale.forLanguageTag(tag)))
        return context.createConfigurationContext(config)
    }

    fun getTag(context: Context): String {
        val fromFile = runCatching {
            val file = File(context.filesDir, MIRROR_FILE)
            if (file.isFile) file.readText(Charsets.UTF_8).trim() else null
        }.getOrNull()
        val raw = fromFile ?: runCatching {
            context.getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE)
                .getString(KEY_TAG, "")
                .orEmpty()
                .trim()
        }.getOrDefault("")
        return if (raw in SUPPORTED_TAGS) raw else ""
    }

    fun setTag(context: Context, tag: String) {
        val normalized = if (tag in SUPPORTED_TAGS) tag else ""
        runCatching {
            context.getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE)
                .edit()
                .putString(KEY_TAG, normalized)
                .commit()
        }
        runCatching {
            val file = File(context.filesDir, MIRROR_FILE)
            file.parentFile?.mkdirs()
            file.writeText(normalized, Charsets.UTF_8)
        }
        remember(context, normalized)
    }

    fun wrap(context: Context): Context {
        val tag = getTag(context)
        if (cached?.tag != tag) remember(context, tag)
        return localized(context, tag)
    }

    fun currentLocale(context: Context): Locale {
        val tag = cachedFor(context).tag
        if (tag.isNotEmpty()) return Locale.forLanguageTag(tag)
        val locales = context.resources.configuration.locales
        return if (!locales.isEmpty) locales[0] else Locale.getDefault()
    }

    fun getString(context: Context, @StringRes resId: Int, vararg formatArgs: Any): String {
        val localized = cachedFor(context).context
        return if (formatArgs.isEmpty()) {
            localized.getString(resId)
        } else {
            localized.getString(resId, *formatArgs)
        }
    }

    fun optionLabel(context: Context, option: Option): String =
        option.nativeLabel ?: getString(context, R.string.app_language_system)
}
