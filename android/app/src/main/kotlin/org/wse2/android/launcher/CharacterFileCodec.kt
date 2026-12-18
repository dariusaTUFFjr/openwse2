package org.wse2.android.launcher

/**
 * Lossless parser and serializer for Mount & Blade: Warband / WSE2 exported character `.txt` files.
 *
 * Preserves original line endings (CRLF or LF), blank lines, comments, unknown/modded keys,
 * and exact whitespace around `=`. Only edited values are rewritten.
 */
enum class CharacterSection(val label: String) {
    PROFILE("Profile & Points"),
    ATTRIBUTES("Attributes"),
    SKILLS("Skills"),
    WEAPONS("Proficiencies"),
    OTHER("Face & Other")
}

data class CharacterField(
    val lineIndex: Int,
    val key: String,
    val label: String,
    val value: String,
    val section: CharacterSection,
    val isNumeric: Boolean,
    val step: Long = 1L
)

data class CharacterDocument(
    val lines: List<String>,
    val lineEnding: String,
    val trailingNewline: Boolean,
    val fields: List<CharacterField>
)

object CharacterFileCodec {
    private val KEY_VALUE_RE = Regex("^(\\s*)([^=#;\\r\\n]+?)(\\s*=\\s*)(.*)$")

    private val PROFILE_KEYS = setOf(
        "name", "xp", "money", "attribute_points", "skill_points", "weapon_points"
    )
    private val ATTRIBUTE_KEYS = setOf(
        "strength", "agility", "intelligence", "charisma"
    )
    private val SKILL_KEYS = setOf(
        "trade", "leadership", "prisoner_management", "persuasion", "engineer",
        "first_aid", "surgery", "wound_treatment", "inventory_management",
        "spotting", "path-finding", "path_finding", "tactics", "tracking",
        "trainer", "looting", "horse_archery", "riding", "athletics", "shield",
        "weapon_master", "power_draw", "power_throw", "power_strike", "ironflesh"
    )
    private val WEAPON_KEYS = setOf(
        "one_handed_weapons", "two_handed_weapons", "polearms",
        "archery", "crossbows", "throwing", "firearms"
    )

    private val LABELS = mapOf(
        "name" to "Name",
        "xp" to "Experience (XP)",
        "money" to "Denars (Money)",
        "attribute_points" to "Attribute points",
        "skill_points" to "Skill points",
        "weapon_points" to "Weapon points",
        "strength" to "Strength",
        "agility" to "Agility",
        "intelligence" to "Intelligence",
        "charisma" to "Charisma",
        "trade" to "Trade",
        "leadership" to "Leadership",
        "prisoner_management" to "Prisoner management",
        "persuasion" to "Persuasion",
        "engineer" to "Engineer",
        "first_aid" to "First aid",
        "surgery" to "Surgery",
        "wound_treatment" to "Wound treatment",
        "inventory_management" to "Inventory management",
        "spotting" to "Spotting",
        "path-finding" to "Path-finding",
        "path_finding" to "Path-finding",
        "tactics" to "Tactics",
        "tracking" to "Tracking",
        "trainer" to "Trainer",
        "looting" to "Looting",
        "horse_archery" to "Horse archery",
        "riding" to "Riding",
        "athletics" to "Athletics",
        "shield" to "Shield",
        "weapon_master" to "Weapon master",
        "power_draw" to "Power draw",
        "power_throw" to "Power throw",
        "power_strike" to "Power strike",
        "ironflesh" to "Ironflesh",
        "one_handed_weapons" to "One-handed weapons",
        "two_handed_weapons" to "Two-handed weapons",
        "polearms" to "Polearms",
        "archery" to "Archery",
        "crossbows" to "Crossbows",
        "throwing" to "Throwing",
        "firearms" to "Firearms",
        "face_key_1" to "Face key 1",
        "face_key_2" to "Face key 2",
        "charfile_version" to "File version"
    )

    fun sectionFor(key: String): CharacterSection {
        val k = key.trim().lowercase()
        return when {
            k in PROFILE_KEYS -> CharacterSection.PROFILE
            k in ATTRIBUTE_KEYS -> CharacterSection.ATTRIBUTES
            k in SKILL_KEYS -> CharacterSection.SKILLS
            k in WEAPON_KEYS -> CharacterSection.WEAPONS
            else -> CharacterSection.OTHER
        }
    }

    fun labelFor(key: String): String {
        val k = key.trim().lowercase()
        LABELS[k]?.let { return it }
        return key.trim()
            .replace('_', ' ')
            .replace('-', ' ')
            .replaceFirstChar { if (it.isLowerCase()) it.titlecase() else it.toString() }
    }

    private fun stepFor(key: String): Long {
        val k = key.trim().lowercase()
        return when (k) {
            "xp" -> 1000L
            "money" -> 1000L
            "one_handed_weapons", "two_handed_weapons", "polearms",
            "archery", "crossbows", "throwing", "firearms" -> 10L
            else -> 1L
        }
    }

    fun parse(rawText: String): CharacterDocument {
        val lineEnding = if (rawText.contains("\r\n")) "\r\n" else "\n"
        val normalized = rawText.replace("\r\n", "\n").replace("\r", "\n")
        val trailingNewline = normalized.endsWith("\n")
        val splitLines = if (normalized.isEmpty()) {
            emptyList()
        } else {
            val parts = normalized.split("\n")
            if (trailingNewline) parts.dropLast(1) else parts
        }

        val fields = ArrayList<CharacterField>()
        for (i in splitLines.indices) {
            val line = splitLines[i]
            val trimmed = line.trimStart()
            if (trimmed.isEmpty() || trimmed.startsWith("#") || trimmed.startsWith("//") || trimmed.startsWith(";")) {
                continue
            }
            val m = KEY_VALUE_RE.matchEntire(line) ?: continue
            val key = m.groupValues[2].trim()
            if (key.isEmpty()) continue
            val value = m.groupValues[4].trim()
            val isNumeric = value.isNotEmpty() && value.toLongOrNull() != null &&
                !key.lowercase().startsWith("face_key") &&
                key.lowercase() != "charfile_version" &&
                key.lowercase() != "name"
            fields.add(
                CharacterField(
                    lineIndex = i,
                    key = key,
                    label = labelFor(key),
                    value = value,
                    section = sectionFor(key),
                    isNumeric = isNumeric,
                    step = stepFor(key)
                )
            )
        }
        return CharacterDocument(
            lines = splitLines,
            lineEnding = lineEnding,
            trailingNewline = trailingNewline,
            fields = fields
        )
    }

    fun serialize(doc: CharacterDocument, updatedValuesByLine: Map<Int, String>): String {
        val outLines = doc.lines.toMutableList()
        for (field in doc.fields) {
            val rawNew = updatedValuesByLine[field.lineIndex] ?: continue
            val sanitized = rawNew.replace("\r", "").replace("\n", "")
            if (sanitized == field.value) continue
            val originalLine = outLines[field.lineIndex]
            val m = KEY_VALUE_RE.matchEntire(originalLine) ?: continue
            val prefix = m.groupValues[1] + m.groupValues[2] + m.groupValues[3]
            outLines[field.lineIndex] = prefix + sanitized
        }
        val body = outLines.joinToString(doc.lineEnding)
        return if (doc.trailingNewline) body + doc.lineEnding else body
    }
}
