package dev.servicemode.protocol;

import java.util.List;
import java.util.Locale;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

/**
 * Helper for original Samsung ServiceMode menu navigation and ASCII/key input.
 */
public final class ServiceModeMenuParser {
    // Matches "1) Label", "1. Label", and Samsung band rows like "Automatic[1]"
    private static final Pattern PUNCT_KEY = Pattern.compile("^\\s*([0-9A-Za-z])[).]\\s+");
    private static final Pattern AUTOMATIC_BRACKET_KEY = Pattern.compile("^\\s*Automatic\\s*\\[([0-9A-Za-z])]");
    // Matches MediaTek Samsung rows like "NR Setting : [2] ENABLE_NSA_ONLY" while ignoring
    // RF telemetry rows like "Slice ID SD[0]       :" or "NR [n78] RSRP:-95".
    private static final Pattern COLON_BRACKET_KEY =
            Pattern.compile("^\\s*[A-Za-z0-9 /_-]+:\\s*\\[\\s*([0-9A-Za-z])\\s*]\\s+\\S");

    private static boolean hasHexAlpha(String s) {
        for (int i = 0; i < s.length(); i++) {
            char c = s.charAt(i);
            if ((c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F')) return true;
        }
        return false;
    }

    private ServiceModeMenuParser() {}

    /**
     * Extracts the single uppercase selectable menu key from a screen row,
     * or returns null if the row is static/informational.
     * Matches Samsung ModemServiceMode onItemClick(): supports padded brackets
     * like "[ 1 ]" while skipping "[  ]" and "*".
     */
    public static Character extractSelectableKey(String row) {
        if (row == null || row.isEmpty()) return null;
        String trimmed = row.trim();
        if (trimmed.startsWith("[")) {
            int idx2 = trimmed.indexOf(']');
            if (idx2 > 1) {
                String inner = trimmed.substring(1, idx2);
                String innerTrim = inner.trim();
                if (innerTrim.length() == 1 && !"*".equals(innerTrim)) {
                    char mapped = parseKeyValueForModem(innerTrim.charAt(0));
                    if (SamsungOemFrameEncoder.isAllowedKey(mapped)) {
                        return mapped;
                    }
                }
            }
            return null;
        }
        Matcher am = AUTOMATIC_BRACKET_KEY.matcher(row);
        if (am.find()) {
            return parseKeyValueForModem(am.group(1).charAt(0));
        }
        Matcher cm = COLON_BRACKET_KEY.matcher(row);
        if (cm.find()) {
            char mapped = parseKeyValueForModem(cm.group(1).charAt(0));
            if (SamsungOemFrameEncoder.isAllowedKey(mapped)) {
                return mapped;
            }
        }
        Matcher pm = PUNCT_KEY.matcher(row);
        if (pm.find()) {
            return parseKeyValueForModem(pm.group(1).charAt(0));
        }
        return null;
    }

    /**
     * Direct port of Samsung ModemServiceMode ServiceModeApp.ParseKeyValueForModem(char):
     * maps '-' (0x2D) to '*' (0x2A), and lowercase hex letters 'a'..'f' to 'A'..'F'.
     */
    public static char parseKeyValueForModem(char ch) {
        if (ch == '-') return '*';
        if (ch >= 'a' && ch <= 'z') return Character.toUpperCase(ch);
        return ch;
    }

    /**
     * Returns true if the screen appears to prompt for manual ASCII / AP / NET1 / NET2 input.
     */
    public static boolean isAsciiInputScreen(List<String> rows) {
        if (rows == null || rows.isEmpty()) return false;
        int selectableCount = 0;
        boolean hasPrompt = false;
        for (String r : rows) {
            if (r == null) continue;
            if (extractSelectableKey(r) != null) {
                selectableCount++;
                if (selectableCount >= 2) {
                    return false; // Menu screen (e.g. [1] AP, [2] NET1, [3] NET2)
                }
            }
            String u = r.toUpperCase(Locale.US);
            if (u.contains("RSRP") || u.contains("RSRQ") || u.contains("SINR")
                    || u.contains("RSSI") || u.contains("EARFCN(") || u.contains("NR_ARFCN")) {
                return false; // Read-only RF telemetry screen (e.g. *#0011# Basic Info)
            }
            if (!hasPrompt) {
                if (u.contains("INPUT") || u.contains("KEY :") || u.contains("KEY:")
                        || u.contains("ENTER ") || u.contains("ASCII")
                        || u.contains("AP/NET") || u.contains("NET1") || u.contains("NET2")
                        || u.contains("HEX")) {
                    hasPrompt = true;
                }
            }
        }
        return hasPrompt;
    }

    /**
     * Parses either literal key text ("0000", "Q", "1234#") or ASCII/hex codes
     * ("0x30 0x30", "65 66", "41,42") into a validated uppercase ASCII key string.
     * Throws IllegalArgumentException if any token or resulting key is invalid.
     */
    public static String parseKeyInput(String raw, boolean asciiCodeMode) {
        if (raw == null) {
            throw new IllegalArgumentException("Input is empty");
        }
        String trimmed = raw.trim();
        if (trimmed.isEmpty()) {
            throw new IllegalArgumentException("Input is empty");
        }

        if (!asciiCodeMode) {
            StringBuilder mapped = new StringBuilder(trimmed.length());
            for (int i = 0; i < trimmed.length(); i++) {
                char c = parseKeyValueForModem(trimmed.charAt(i));
                SamsungOemFrameEncoder.encodeKey(c);
                mapped.append(c);
            }
            return mapped.toString();
        }

        // ASCII / hex code mode: split on whitespace or commas, and use ONE base per entry
        // so "0x41 54 54" parses consistently as hex ("ATT") rather than mixing bases ("A66").
        String[] rawTokens = trimmed.split("[\\s,;]+");
        boolean useHex = false;
        for (String tok : rawTokens) {
            if (tok.isEmpty()) continue;
            if (tok.startsWith("0x") || tok.startsWith("0X") || hasHexAlpha(tok)) {
                useHex = true;
                break;
            }
        }
        StringBuilder out = new StringBuilder(rawTokens.length);
        for (String tok : rawTokens) {
            if (tok.isEmpty()) continue;
            int code;
            try {
                if (useHex) {
                    String hexTok = (tok.startsWith("0x") || tok.startsWith("0X"))
                            ? tok.substring(2) : tok;
                    if (hexTok.isEmpty()) {
                        throw new NumberFormatException("empty hex token");
                    }
                    code = Integer.parseInt(hexTok, 16);
                } else {
                    code = Integer.parseInt(tok, 10);
                }
            } catch (NumberFormatException e) {
                throw new IllegalArgumentException("Invalid ASCII/hex code: " + tok);
            }
            if (code < 0x20 || code > 0x7E) {
                throw new IllegalArgumentException("Code out of printable ASCII range: " + tok);
            }
            char c = Character.toUpperCase((char) code);
            SamsungOemFrameEncoder.encodeKey(c);
            out.append(c);
        }
        if (out.length() == 0) {
            throw new IllegalArgumentException("No valid ASCII codes entered");
        }
        return out.toString();
    }

    /** Samsung RIL wire_id values observed in MiscRespBuilder::BuildSvcModeResponse. */
    public static final int WIRE_ID_KEY_ECHO = 9;
    public static final int WIRE_ID_CONFIRMATION = 256;

    /** Refresh timing constants matching Samsung ModemServiceMode AnalisysString(). */
    public static final long REFRESH_DELAY_FAST_MS = 200L;
    public static final long REFRESH_DELAY_NORMAL_MS = 1500L;

    /**
     * Returns true if any of the first 3 non-empty rows indicates the modem has ended ServiceMode.
     */
    public static boolean isEndServiceModeScreen(List<String> rows) {
        if (rows == null || rows.isEmpty()) return false;
        int checked = 0;
        for (String r : rows) {
            if (r == null) continue;
            String t = r.trim();
            if (t.isEmpty()) continue;
            if (t.toLowerCase(Locale.US).contains("end service mode")) return true;
            checked++;
            if (checked >= 3) break;
        }
        return false;
    }

    /**
     * Direct port of Samsung ModemServiceMode ServiceModeApp.AnalisysString()
     * + TmpFixFunc() refresh state machine.
     * Returns true when the screen should auto-refresh (1500ms) rather than stay idle.
     */
    public static boolean isLiveStatusScreen(List<String> rows) {
        if (rows == null || rows.isEmpty()) return false;
        if (isEndServiceModeScreen(rows)) return false;
        if (isAsciiInputScreen(rows)) return false;
        String r0 = rows.get(0) == null ? "" : rows.get(0);
        String r1 = rows.size() > 1 && rows.get(1) != null ? rows.get(1) : "";
        boolean hasBracketMenu = false;
        int scanLimit = Math.min(6, rows.size());
        for (int i = 0; i < scanLimit; i++) {
            if (extractSelectableKey(rows.get(i)) != null) {
                hasBracketMenu = true;
                break;
            }
        }
        if (hasBracketMenu) {
            // TmpFixFunc(): incomplete band menus still need a fast refresh.
            boolean bandPrefix = r0.contains("Automatic[")
                    || r0.contains("[1] WCDMA 850")
                    || r0.contains("[1] GSM 850");
            return bandPrefix && !r1.contains("[2]");
        }
        // Single-row text-only confirmation frames stay static.
        int nonEmpty = 0;
        for (String r : rows) {
            if (r != null && !r.trim().isEmpty()) {
                nonEmpty++;
            }
        }
        return nonEmpty > 1;
    }

    /**
     * Determines whether a decoded ServiceMode display frame is empty or a key echo
     * rather than an actual menu/status or confirmation screen.
     */
    public static boolean isEchoOrEmpty(DisplayDecoder.Result res, String sentKeys) {
        if (res == null || res.status != DisplayDecoder.Status.DISPLAY) return true;
        int nonEmpty = 0;
        DisplayDecoder.Row firstRow = null;
        String firstText = "";
        for (DisplayDecoder.Row r : res.rows) {
            String t = r.text == null ? "" : r.text.trim();
            if (!t.isEmpty()) {
                nonEmpty++;
                if (nonEmpty == 1) {
                    firstRow = r;
                    firstText = t;
                }
            }
        }
        if (nonEmpty == 0 || firstRow == null) return true;
        int widBe = firstRow.wireId();
        // Explicit confirmation frame (big-endian 0x0100, e.g. "Removed NR whitelist.") is never a key echo.
        if (nonEmpty == 1 && widBe == WIRE_ID_CONFIRMATION) {
            return false;
        }
        // Full-sized key echo frame identified by big-endian wire_id == 0x0009.
        if (nonEmpty == 1 && widBe == WIRE_ID_KEY_ECHO) {
            return true;
        }
        // Fallback: Samsung CP may echo ANY single-character key (including a previous key
        // right after pressing Back/'\') before sending the actual screen.
        if (nonEmpty == 1 && firstText.length() <= 1) return true;
        if (nonEmpty == 1 && sentKeys != null
                && firstText.equalsIgnoreCase(sentKeys.trim())) {
            return true;
        }
        return false;
    }
}
