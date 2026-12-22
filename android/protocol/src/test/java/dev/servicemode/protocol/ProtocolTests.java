package dev.servicemode.protocol;

import java.io.ByteArrayInputStream;
import java.nio.charset.StandardCharsets;
import java.util.Arrays;

/**
 * Standalone JVM unit tests for :protocol (zero external test deps).
 */
public final class ProtocolTests {
    private static int passed = 0;

    private static void check(boolean cond, String name) {
        if (!cond) throw new AssertionError("FAIL: " + name);
        passed++;
        System.out.println("PASS: " + name);
    }

    public static void main(String[] args) throws Exception {
        // 1. Frame encoder byte-exact parity with SamsungOemFrameEncoder.h
        check(Arrays.equals(SamsungOemFrameEncoder.encodeOpen(),
                new byte[] {0x01, 0x01, 0x00, 0x08, 0x04, 0x01, 0x23, 0x00}), "encodeOpen");
        check(Arrays.equals(SamsungOemFrameEncoder.encodeOpen(
                SamsungOemFrameEncoder.BASIC_INFO_MODE_TYPE,
                SamsungOemFrameEncoder.BASIC_INFO_SUB_TYPE),
                new byte[] {0x01, 0x01, 0x00, 0x08, 0x04, 0x04, 0x00, 0x00}), "encodeOpen BASIC_INFO");
        check(Arrays.equals(SamsungOemFrameEncoder.encodeClose(),
                new byte[] {0x01, 0x02, 0x00, 0x06, 0x04, 0x01}), "encodeClose");
        check(Arrays.equals(SamsungOemFrameEncoder.encodeClose(
                SamsungOemFrameEncoder.BASIC_INFO_MODE_TYPE,
                SamsungOemFrameEncoder.BASIC_INFO_SUB_TYPE),
                new byte[] {0x01, 0x02, 0x00, 0x06, 0x04, 0x04}), "encodeClose BASIC_INFO");
        check(Arrays.equals(SamsungOemFrameEncoder.encodeRefresh(),
                new byte[] {0x01, 0x03, 0x00, 0x07, 0x04, 0x00, 0x01}), "encodeRefresh");
        check(Arrays.equals(SamsungOemFrameEncoder.encodeKey('1'),
                new byte[] {0x01, 0x03, 0x00, 0x07, 0x04, '1', 0x00}), "encodeKey('1')");
        check(Arrays.equals(SamsungOemFrameEncoder.encodeKey('Q'),
                new byte[] {0x01, 0x03, 0x00, 0x07, 0x04, 'Q', 0x00}), "encodeKey('Q')");
        boolean threw = false;
        try { SamsungOemFrameEncoder.encodeKey('a'); } catch (IllegalArgumentException ok) { threw = true; }
        check(threw, "encodeKey rejects lowercase");

        // 2. DisplayDecoder FULL standard 3400-byte frame
        DisplayDecoder dec = new DisplayDecoder();
        byte[] frame = new byte[DisplayDecoder.Format.STANDARD.width * DisplayDecoder.Format.STANDARD.rows];
        String line0 = "SERVICE MODE";
        String line1 = "[1] DEBUG SCREEN";
        frame[0] = 0; frame[1] = 0;
        System.arraycopy(line0.getBytes(StandardCharsets.US_ASCII), 0, frame, 2, line0.length());
        int off1 = DisplayDecoder.Format.STANDARD.width;
        frame[off1] = 1; frame[off1 + 1] = 0;
        System.arraycopy(line1.getBytes(StandardCharsets.US_ASCII), 0, frame, off1 + 2, line1.length());
        DisplayDecoder.Result r = dec.decode(frame, DisplayDecoder.Format.STANDARD, DisplayDecoder.Kind.FULL);
        check(r.status == DisplayDecoder.Status.DISPLAY && r.rows.size() == 100, "decode FULL 100 rows");
        check(line0.equals(r.rows.get(0).text) && line1.equals(r.rows.get(1).text), "decode row texts");

        // 3. DisplayDecoder empty / malformed
        check(dec.decode(new byte[0], DisplayDecoder.Format.STANDARD, DisplayDecoder.Kind.FULL).status
                == DisplayDecoder.Status.NO_UPDATE, "decode empty -> NO_UPDATE");
        check(dec.decode(new byte[17], DisplayDecoder.Format.STANDARD, DisplayDecoder.Kind.FULL).status
                == DisplayDecoder.Status.MALFORMED, "decode short -> MALFORMED");

        // 4. BridgeWireProtocol round-trip
        byte[] json = "{\"ok\":true}".getBytes(StandardCharsets.UTF_8);
        byte[] wire = BridgeWireProtocol.encode(BridgeWireProtocol.MSG_HELLO_RSP, BridgeWireProtocol.SLOT_NONE, json);
        check(wire.length == 8 + json.length && wire[0] == 'S' && wire[1] == 1, "wire encode header");
        BridgeWireProtocol.Frame parsed = BridgeWireProtocol.readFrame(new ByteArrayInputStream(wire));
        check(parsed.type == BridgeWireProtocol.MSG_HELLO_RSP
                && parsed.slot == BridgeWireProtocol.SLOT_NONE
                && Arrays.equals(parsed.payload, json), "wire round-trip");

        // 5. ServiceModeMenuParser (tap selection & ASCII/hex code input)
        check(Character.valueOf('1').equals(ServiceModeMenuParser.extractSelectableKey("[1] DEBUG SCREEN")),
                "extractSelectableKey [1]");
        check(Character.valueOf('A').equals(ServiceModeMenuParser.extractSelectableKey("  [a] BAND SELECTION")),
                "extractSelectableKey [a] -> A");
        check(Character.valueOf('2').equals(ServiceModeMenuParser.extractSelectableKey("2. UE SETTING")),
                "extractSelectableKey 2.");
        check(Character.valueOf('#').equals(ServiceModeMenuParser.extractSelectableKey("[#] CONFIRM")),
                "extractSelectableKey [#]");
        check(ServiceModeMenuParser.extractSelectableKey("RAT: LTE B3 1800MHz") == null,
                "extractSelectableKey ignores info row");
        check(ServiceModeMenuParser.isAsciiInputScreen(Arrays.asList("AP/NET1 CONFIG", "INPUT KEY :")),
                "isAsciiInputScreen detects AP/NET1");
        check("0000".equals(ServiceModeMenuParser.parseKeyInput("0000", false)),
                "parseKeyInput literal");
        check("AQ".equals(ServiceModeMenuParser.parseKeyInput("0x41 81", true)),
                "parseKeyInput hex + decimal ASCII");
        boolean badAscii = false;
        try { ServiceModeMenuParser.parseKeyInput("41", true); } catch (IllegalArgumentException ok) { badAscii = true; }
        check(badAscii, "parseKeyInput rejects disallowed ASCII code");

        // 6. MSG_IND_EVENT round-trip
        byte[] indWire = BridgeWireProtocol.encode(BridgeWireProtocol.MSG_IND_EVENT, (byte) 0, frame);
        BridgeWireProtocol.Frame indParsed = BridgeWireProtocol.readFrame(new ByteArrayInputStream(indWire));
        check(indParsed.type == BridgeWireProtocol.MSG_IND_EVENT && indParsed.slot == 0
                && indParsed.payload.length == frame.length, "wire MSG_IND_EVENT round-trip");

        // 7. wire_id-based echo vs confirmation detection
        byte[] echoFrame = new byte[3400];
        echoFrame[0] = 0x00;
        echoFrame[1] = 0x09; // wire_id = 9 (key echo)
        echoFrame[2] = '3';
        DisplayDecoder.Result echoRes = dec.decode(echoFrame, DisplayDecoder.Format.STANDARD, DisplayDecoder.Kind.FULL);
        check(ServiceModeMenuParser.isEchoOrEmpty(echoRes, "3"), "wire_id=9 detected as echo");
        check(ServiceModeMenuParser.isEchoOrEmpty(echoRes, "\\"), "wire_id=9 detected as echo for Back");

        byte[] confirmFrame = new byte[3400];
        confirmFrame[0] = 0x01;
        confirmFrame[1] = 0x00; // wire_id = 256 (confirmation)
        String confirmText = "Removed NR whitelist.";
        System.arraycopy(confirmText.getBytes(StandardCharsets.US_ASCII), 0, confirmFrame, 2, confirmText.length());
        DisplayDecoder.Result confirmRes = dec.decode(confirmFrame, DisplayDecoder.Format.STANDARD, DisplayDecoder.Kind.FULL);
        check(!ServiceModeMenuParser.isEchoOrEmpty(confirmRes, "3"), "wire_id=256 confirmation NOT treated as echo");

        byte[] confirmSingle = new byte[3400];
        confirmSingle[0] = 0x01;
        confirmSingle[1] = 0x00;
        confirmSingle[2] = '1';
        DisplayDecoder.Result confirmSingleRes = dec.decode(confirmSingle, DisplayDecoder.Format.STANDARD, DisplayDecoder.Kind.FULL);
        check(!ServiceModeMenuParser.isEchoOrEmpty(confirmSingleRes, "1"), "wire_id=256 single-char NOT treated as echo");

        // 8. Automatic live status screen detection
        check(!ServiceModeMenuParser.isLiveStatusScreen(Arrays.asList(
                " MAIN MENU2", " [1] PROTOCOL STATE", " [2] UE SETTING & INFO")),
                "isLiveStatusScreen false for MAIN MENU2");
        check(!ServiceModeMenuParser.isLiveStatusScreen(Arrays.asList(
                " PROTOCOL MENU2", " [1] BASIC INFORMATION", " [2] AS INFORMATION")),
                "isLiveStatusScreen false for PROTOCOL MENU2");
        check(ServiceModeMenuParser.isLiveStatusScreen(Arrays.asList(
                " BASIC INFORMATION", " LTE B3 BW:20 PCI:123", " RSRP:-92 RSRQ:-11")),
                "isLiveStatusScreen true for BASIC INFORMATION");
        check(ServiceModeMenuParser.isLiveStatusScreen(Arrays.asList(
                " Band Info", " NR5G_BAND: n78", " SINR: 15")),
                "isLiveStatusScreen true for Band Info");
        check(!ServiceModeMenuParser.isLiveStatusScreen(Arrays.asList(
                "AP/NET1 CONFIG", "INPUT KEY :")),
                "isLiveStatusScreen false for AP/NET1 input");
        check(!ServiceModeMenuParser.isLiveStatusScreen(Arrays.asList(
                "Removed NR whitelist.")),
                "isLiveStatusScreen false for confirmation");

        // 9. Samsung ModemServiceMode.apk algorithms
        check(Character.valueOf('1').equals(ServiceModeMenuParser.extractSelectableKey("[ 1 ] PROTOCOL")),
                "extractSelectableKey padded [ 1 ]");
        check(ServiceModeMenuParser.extractSelectableKey("[  ] EMPTY") == null,
                "extractSelectableKey skips [  ]");
        check(ServiceModeMenuParser.extractSelectableKey("[*] STAR") == null,
                "extractSelectableKey skips [*]");
        check("*0".equals(ServiceModeMenuParser.parseKeyInput("-0", false)),
                "parseKeyInput maps '-' to '*'");
        check(ServiceModeMenuParser.isEndServiceModeScreen(Arrays.asList("End service mode")),
                "isEndServiceModeScreen detects End service mode");
        check(ServiceModeMenuParser.isLiveStatusScreen(Arrays.asList("Automatic[1]", "")),
                "TmpFixFunc refreshes incomplete band menu");
        check(!ServiceModeMenuParser.isLiveStatusScreen(Arrays.asList("[1] WCDMA 850", "[2] WCDMA 1900")),
                "TmpFixFunc does not refresh complete band menu");
        check(ServiceModeMenuParser.extractSelectableKey("LTE [B3] BW:20") == null,
                "extractSelectableKey ignores mid-row [B3]");
        check(ServiceModeMenuParser.extractSelectableKey("NR [n78] RSRP:-95") == null,
                "extractSelectableKey ignores mid-row [n78]");
        check(Character.valueOf('1').equals(ServiceModeMenuParser.extractSelectableKey("Automatic[1]")),
                "extractSelectableKey supports Automatic[1]");
        check(ServiceModeMenuParser.isLiveStatusScreen(Arrays.asList("NR [n78] STATUS", "RRC [IDLE]")),
                "isLiveStatusScreen true for telemetry with [n78]/[IDLE]");
        check(!ServiceModeMenuParser.isAsciiInputScreen(Arrays.asList(
                "IMEI PRE CFG SIMULATION", "[1] AP", "[2] NET1", "[3] NET2", "[4] Write")),
                "isAsciiInputScreen false for IMEI PRE CFG menu");

        // 10. Flexible fallback decoder (variable row count + non-ASCII sanitization)
        byte[] shortFrame = new byte[12 * 34];
        byte[] shortTxt = "TEMP MENU".getBytes(java.nio.charset.StandardCharsets.US_ASCII);
        System.arraycopy(shortTxt, 0, shortFrame, 2, shortTxt.length);
        check(dec.decode(shortFrame, DisplayDecoder.Format.STANDARD, DisplayDecoder.Kind.FULL).status
                        == DisplayDecoder.Status.MALFORMED,
                "strict decode rejects 12x34 short frame");
        DisplayDecoder.Result flexShort = dec.decodeFlexible(shortFrame, DisplayDecoder.Format.STANDARD);
        check(flexShort.status == DisplayDecoder.Status.DISPLAY
                        && flexShort.rows.size() == 12
                        && "TEMP MENU".equals(flexShort.rows.get(0).text),
                "decodeFlexible accepts 12x34 short frame");

        byte[] nonAsciiFrame = new byte[100 * 34];
        nonAsciiFrame[2] = 'T';
        nonAsciiFrame[3] = (byte) 0xB0;
        nonAsciiFrame[4] = 'C';
        check(dec.decode(nonAsciiFrame, DisplayDecoder.Format.STANDARD, DisplayDecoder.Kind.FULL).status
                        == DisplayDecoder.Status.MALFORMED,
                "strict decode rejects non-ASCII 0xB0 byte");
        DisplayDecoder.Result flexNonAscii = dec.decodeFlexible(nonAsciiFrame, DisplayDecoder.Format.STANDARD);
        check(flexNonAscii.status == DisplayDecoder.Status.DISPLAY
                        && "T?C".equals(flexNonAscii.rows.get(0).text),
                "decodeFlexible sanitizes 0xB0 to '?'");

        System.out.println("ALL " + passed + " PROTOCOL TESTS PASSED");
    }
}
