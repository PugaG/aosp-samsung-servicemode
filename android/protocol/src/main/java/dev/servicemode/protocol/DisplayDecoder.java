package dev.servicemode.protocol;

import java.nio.ByteBuffer;
import java.nio.charset.CharacterCodingException;
import java.nio.charset.Charset;
import java.nio.charset.CodingErrorAction;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Collections;
import java.util.HashSet;
import java.util.List;
import java.util.Set;

/**
 * Direct port of verified 0.5.1-live DisplayDecoder.java.
 */
public final class DisplayDecoder {
    public enum Format {
        STANDARD(34, 100), WIDE(42, 120);
        public final int width, rows;
        Format(int width, int rows) { this.width = width; this.rows = rows; }
    }

    public enum Kind { FULL, PATCH, ECHO, ACK }
    public enum Status { DISPLAY, NO_UPDATE, MALFORMED }
    public enum Profile {
        SYNTHETIC_ASCII(StandardCharsets.US_ASCII, true),
        SYNTHETIC_UTF8(StandardCharsets.UTF_8, true),
        ARCHIVED_A52S_ASCII(StandardCharsets.US_ASCII, false);

        public final Charset charset;
        public final boolean patchPositionsKnown;
        Profile(Charset charset, boolean patchPositionsKnown) {
            this.charset = charset;
            this.patchPositionsKnown = patchPositionsKnown;
        }
    }

    public static final class Row {
        public final int position, header0, header1;
        public final String text;
        public Row(int position, int header0, int header1, String text) {
            this.position = position;
            this.header0 = header0;
            this.header1 = header1;
            this.text = text;
        }

        /** 16-bit big-endian wire row identifier from bytes [0..1] of the row. */
        public int wireId() {
            return ((header0 & 0xFF) << 8) | (header1 & 0xFF);
        }

        /** 16-bit little-endian wire row identifier from bytes [0..1] of the row. */
        public int wireIdLe() {
            return (header0 & 0xFF) | ((header1 & 0xFF) << 8);
        }
    }

    public static final class Result {
        public final Status status;
        public final List<Row> rows;
        public Result(Status status, List<Row> rows) {
            this.status = status;
            this.rows = Collections.unmodifiableList(new ArrayList<>(rows));
        }
        private Result(Status status, List<Row> rows, boolean wrapDirectly) {
            this.status = status;
            this.rows = wrapDirectly ? Collections.unmodifiableList(rows)
                    : Collections.unmodifiableList(new ArrayList<>(rows));
        }
    }

    public Result decode(byte[] payload, Format format, Kind kind) {
        return decode(payload, format, kind, Profile.SYNTHETIC_ASCII);
    }

    public Result decode(byte[] payload, Format format, Kind kind, Profile profile) {
        if (payload == null || kind == null || profile == null) return result(Status.MALFORMED);
        if (payload.length == 0) return result(Status.NO_UPDATE);
        if (format == null || payload.length > format.rows * format.width
                || payload.length % format.width != 0) return result(Status.MALFORMED);
        if (kind == Kind.ECHO || kind == Kind.ACK) return result(Status.NO_UPDATE);
        int count = payload.length / format.width;
        if ((kind == Kind.FULL && count != format.rows)
                || (kind == Kind.PATCH && (!profile.patchPositionsKnown || count >= format.rows)))
            return result(Status.MALFORMED);
        List<Row> rows = new ArrayList<>(count);
        Set<Integer> positions = (kind == Kind.PATCH) ? new HashSet<>(count * 2) : null;
        boolean asciiFast = (profile.charset == StandardCharsets.US_ASCII);
        boolean visible = false;
        for (int i = 0; i < count; i++) {
            int start = i * format.width;
            int header0 = payload[start] & 255;
            int header1 = payload[start + 1] & 255;
            int position = kind == Kind.FULL ? i : header0;
            if (positions != null && (position >= format.rows || !positions.add(position))) {
                return result(Status.MALFORMED);
            }
            int end = start + 2;
            while (end < start + format.width && payload[end] != 0) end++;
            int len = end - (start + 2);
            String value;
            if (len == 0) {
                value = "";
            } else if (asciiFast) {
                for (int p = start + 2; p < end; p++) {
                    int b = payload[p] & 0xFF;
                    if (b < 0x20 || b >= 0x7F) return result(Status.MALFORMED);
                    if (b != 0x20) visible = true;
                }
                value = new String(payload, start + 2, len, StandardCharsets.US_ASCII);
            } else {
                try {
                    value = profile.charset.newDecoder().onMalformedInput(CodingErrorAction.REPORT)
                            .onUnmappableCharacter(CodingErrorAction.REPORT)
                            .decode(ByteBuffer.wrap(payload, start + 2, len)).toString();
                } catch (CharacterCodingException invalid) {
                    return result(Status.MALFORMED);
                }
                for (int offset = 0; offset < value.length();) {
                    int character = value.codePointAt(offset);
                    int type = Character.getType(character);
                    if (Character.isISOControl(character) || type == Character.FORMAT
                            || type == Character.LINE_SEPARATOR || type == Character.PARAGRAPH_SEPARATOR)
                        return result(Status.MALFORMED);
                    visible |= !Character.isSpaceChar(character);
                    offset += Character.charCount(character);
                }
            }
            rows.add(new Row(position, header0, header1, value));
        }
        return visible || kind == Kind.PATCH ? new Result(Status.DISPLAY, rows, true) : result(Status.NO_UPDATE);
    }

    /**
     * Flexible fallback decoder for variant Samsung RILs that emit shorter full frames
     * (1 <= count <= format.rows) or stray non-ASCII/control bytes (sanitized to '?').
     */
    public Result decodeFlexible(byte[] payload, Format format) {
        if (payload == null || format == null) return result(Status.MALFORMED);
        if (payload.length == 0) return result(Status.NO_UPDATE);
        if (payload.length > format.rows * format.width || payload.length % format.width != 0) {
            return result(Status.MALFORMED);
        }
        int count = payload.length / format.width;
        if (count < 1 || count > format.rows) return result(Status.MALFORMED);
        List<Row> rows = new ArrayList<>(count);
        boolean visible = false;
        for (int i = 0; i < count; i++) {
            int start = i * format.width;
            int header0 = payload[start] & 0xFF;
            int header1 = payload[start + 1] & 0xFF;
            int end = start + 2;
            while (end < start + format.width && payload[end] != 0) end++;
            int len = end - (start + 2);
            String value;
            if (len == 0) {
                value = "";
            } else {
                char[] chars = new char[len];
                for (int j = 0; j < len; j++) {
                    int b = payload[start + 2 + j] & 0xFF;
                    if (b < 0x20 || b >= 0x7F) {
                        chars[j] = '?';
                        visible = true;
                    } else {
                        chars[j] = (char) b;
                        if (b != 0x20) visible = true;
                    }
                }
                value = new String(chars);
            }
            rows.add(new Row(i, header0, header1, value));
        }
        return visible ? new Result(Status.DISPLAY, rows, true) : result(Status.NO_UPDATE);
    }

    /**
     * Auto-detects the display format for strict STANDARD/WIDE full frames,
     * optional 1-byte SIPC ucNumLine-prefixed frames, and variable-length frames
     * (scoring both strides when payload.length is divisible by both 34 and 42).
     */
    public Result decodeAuto(byte[] payload) {
        if (payload == null || payload.length == 0) return result(Status.NO_UPDATE);
        boolean sawNoUpdate = false;
        Result res = decode(payload, Format.STANDARD, Kind.FULL);
        if (res.status == Status.DISPLAY) return res;
        if (res.status == Status.NO_UPDATE) sawNoUpdate = true;
        res = decode(payload, Format.WIDE, Kind.FULL);
        if (res.status == Status.DISPLAY) return res;
        if (res.status == Status.NO_UPDATE) sawNoUpdate = true;

        // Exact 3500-byte Exynos frame (102 x 34 = 3468 + 32-byte zero pad)
        if (payload.length == 3500 && isAllZero(payload, 3468, 3500)) {
            Result r3500 = decodeRowsFixed(payload, Format.STANDARD.width, 102);
            if (r3500.status == Status.DISPLAY) return r3500;
            if (r3500.status == Status.NO_UPDATE) sawNoUpdate = true;
        }
        // Exact 5160-byte WIDE frame (120 x 42 = 5040 + 120-byte zero pad)
        if (payload.length == 5160 && isAllZero(payload, 5040, 5160)) {
            Result r5160 = decodeRowsFixed(payload, Format.WIDE.width, Format.WIDE.rows);
            if (r5160.status == Status.DISPLAY) return r5160;
            if (r5160.status == Status.NO_UPDATE) sawNoUpdate = true;
        }

        // Check optional 1-byte SIPC ucNumLine prefix (1 + n * width)
        if (payload.length > 1) {
            int n = payload[0] & 0xFF;
            if (n >= 1 && n <= 120) {
                if (payload.length == 1 + n * Format.WIDE.width) {
                    byte[] sliced = java.util.Arrays.copyOfRange(payload, 1, payload.length);
                    Result sr = decodeFlexible(sliced, Format.WIDE);
                    if (sr.status == Status.DISPLAY) return sr;
                    if (sr.status == Status.NO_UPDATE) sawNoUpdate = true;
                } else if (payload.length == 1 + n * Format.STANDARD.width) {
                    byte[] sliced = java.util.Arrays.copyOfRange(payload, 1, payload.length);
                    Result sr = decodeFlexible(sliced, Format.STANDARD);
                    if (sr.status == Status.DISPLAY) return sr;
                    if (sr.status == Status.NO_UPDATE) sawNoUpdate = true;
                }
            }
        }

        // Resolve stride collision when divisible by lcm(34, 42) = 714
        boolean divStd = (payload.length % Format.STANDARD.width == 0)
                && (payload.length / Format.STANDARD.width <= Format.STANDARD.rows);
        boolean divWide = (payload.length % Format.WIDE.width == 0)
                && (payload.length / Format.WIDE.width <= Format.WIDE.rows);
        if (divStd && divWide) {
            Result rStd = decodeFlexible(payload, Format.STANDARD);
            Result rWide = decodeFlexible(payload, Format.WIDE);
            if (rStd.status == Status.DISPLAY && rWide.status == Status.DISPLAY) {
                return scoreFrame(payload, Format.WIDE) > scoreFrame(payload, Format.STANDARD)
                        ? rWide : rStd;
            }
            if (rWide.status == Status.DISPLAY) return rWide;
            if (rStd.status == Status.DISPLAY) return rStd;
            if (rStd.status == Status.NO_UPDATE || rWide.status == Status.NO_UPDATE) {
                sawNoUpdate = true;
            }
        } else if (divStd) {
            Result rStd = decodeFlexible(payload, Format.STANDARD);
            if (rStd.status == Status.DISPLAY) return rStd;
            if (rStd.status == Status.NO_UPDATE) sawNoUpdate = true;
        } else if (divWide) {
            Result rWide = decodeFlexible(payload, Format.WIDE);
            if (rWide.status == Status.DISPLAY) return rWide;
            if (rWide.status == Status.NO_UPDATE) sawNoUpdate = true;
        }
        return sawNoUpdate ? result(Status.NO_UPDATE) : result(Status.MALFORMED);
    }

    private int scoreFrame(byte[] payload, Format format) {
        int count = payload.length / format.width;
        int score = 0;
        int nonEmptyRows = 0;
        for (int i = 0; i < count; i++) {
            int start = i * format.width;
            boolean allZero = true;
            for (int p = start; p < start + format.width; p++) {
                if (payload[p] != 0) {
                    allZero = false;
                    break;
                }
            }
            if (allZero) continue;
            nonEmptyRows++;

            int h0 = payload[start] & 0xFF;
            int h1 = payload[start + 1] & 0xFF;
            if (h0 == i) score += 4;
            else if (h0 <= count) score += 1;
            if (h1 <= 1) score += 2;

            int nulPos = start + 2;
            while (nulPos < start + format.width && payload[nulPos] != 0) nulPos++;
            boolean cleanPad = true;
            for (int p = nulPos; p < start + format.width; p++) {
                if (payload[p] != 0) {
                    cleanPad = false;
                    break;
                }
            }
            score += cleanPad ? 3 : -4;

            int printable = 0;
            int bad = 0;
            for (int p = start + 2; p < nulPos; p++) {
                int b = payload[p] & 0xFF;
                if (b >= 0x20 && b < 0x7F) printable++;
                else bad++;
            }
            if (bad == 0 && printable > 0) score += 2;
            else if (bad > 0) score -= 3 * bad;
        }
        return nonEmptyRows == 0 ? Integer.MIN_VALUE : (score * 100) / nonEmptyRows;
    }

    private static boolean isAllZero(byte[] payload, int from, int to) {
        for (int i = from; i < to; i++) {
            if (payload[i] != 0) return false;
        }
        return true;
    }

    private Result decodeRowsFixed(byte[] payload, int width, int count) {
        List<Row> rows = new ArrayList<>(count);
        boolean visible = false;
        for (int i = 0; i < count; i++) {
            int start = i * width;
            int header0 = payload[start] & 0xFF;
            int header1 = payload[start + 1] & 0xFF;
            int end = start + 2;
            while (end < start + width && payload[end] != 0) end++;
            int len = end - (start + 2);
            String value;
            if (len == 0) {
                value = "";
            } else {
                char[] chars = new char[len];
                for (int j = 0; j < len; j++) {
                    int b = payload[start + 2 + j] & 0xFF;
                    if (b < 0x20 || b >= 0x7F) {
                        chars[j] = '?';
                        visible = true;
                    } else {
                        chars[j] = (char) b;
                        if (b != 0x20) visible = true;
                    }
                }
                value = new String(chars);
            }
            rows.add(new Row(i, header0, header1, value));
        }
        return visible ? new Result(Status.DISPLAY, rows, true) : result(Status.NO_UPDATE);
    }

    private Result result(Status status) { return new Result(status, Collections.emptyList(), true); }
}
