package com.tonikelope.megabasterd;

import java.net.URLEncoder;
import java.nio.charset.StandardCharsets;
import java.util.Base64;

/**
 * After mvn package, run with JDK 11 or later from the repository root:
 * java -cp target/MegaBasterd-8.61-jar-with-dependencies.jar scripts/MegaLinkExtractionSmoke.java
 */
class MegaLinkExtractionSmoke {

    private static final String FILE = "https://mega.nz/file/AbCd1234#file_key";
    private static final String LEGACY_FILE = "https://mega.nz/#!AbCd1234!file_key";
    private static final String FOLDER = "https://mega.nz/folder/EfGh5678#folder_key";
    private static final String LEGACY_FOLDER = "https://mega.nz/#F!EfGh5678!folder_key";

    public static void main(String[] args) throws Exception {
        Base64.Encoder standard = Base64.getEncoder();
        Base64.Encoder urlSafe = Base64.getUrlEncoder().withoutPadding();
        String once = encode(standard, FILE);
        String twice = encode(urlSafe, once);

        expect("null input", null, "");
        expect("direct file", FILE, LEGACY_FILE);
        expect("legacy file", LEGACY_FILE, LEGACY_FILE);
        expect("extension link", "chrome-extension://placeholder/index.html#/file/AbCd1234#file_key", LEGACY_FILE);
        expect("once encoded", once, LEGACY_FILE);
        expect("double encoded with surrounding text", "Links:\n[" + twice + "]\n", LEGACY_FILE);
        expect("duplicate plain and encoded inputs", FILE + "\n" + once + "\n" + twice, LEGACY_FILE);
        expect("file and folder batch", encode(standard, encode(urlSafe, FILE + "\r\n" + FOLDER)),
                LEGACY_FILE + "\n" + LEGACY_FOLDER);

        // The note produces '+' in standard Base64 and '-' in URL-safe Base64.
        String noteAndLink = "ab>\n" + FILE;
        String withPlus = encode(standard, noteAndLink);
        expect("literal plus", withPlus, LEGACY_FILE);
        expect("percent-escaped Base64", URLEncoder.encode(withPlus, "UTF-8"), LEGACY_FILE);
        expect("nested URL-safe alphabet", encode(standard, encode(urlSafe, noteAndLink)), LEGACY_FILE);
        expect("encoded encrypted link", encode(standard, "mega://enc?example"), "mega://enc?example");
        expect("malformed token and valid token", "abc= xyz== " + twice, LEGACY_FILE);
        expect("excess padding", once + "===", "");
        expect("non-link payload", encode(standard, "a note without links"), "");

        String fourLayers = encode(standard, encode(standard, twice));
        expect("four layers", fourLayers, LEGACY_FILE);
        expect("depth limit", encode(standard, fourLayers), "");
        System.out.println("MEGA link extraction smoke checks passed.");
    }

    private static String encode(Base64.Encoder encoder, String text) {
        return encoder.encodeToString(text.getBytes(StandardCharsets.UTF_8));
    }

    private static void expect(String label, String input, String expected) {
        String actual = MiscTools.extractMegaLinksFromString(input);
        if (!expected.equals(actual)) {
            throw new AssertionError(label + ": expected [" + expected + "], got [" + actual + "]");
        }
    }
}
