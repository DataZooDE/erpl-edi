package oracle;

import java.io.ByteArrayInputStream;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.List;
import org.smooks.Smooks;
import org.smooks.io.sink.StringSink;
import org.smooks.io.source.StreamSource;

/**
 * The EDIFACT oracle of make oracle (ADR 0006 decision 17): parses each INVOIC with Smooks' D96A or D01B DFDL schema in
 * full validation (segment order, groups, mandatory elements, lengths, character types, code lists) and prints
 * "OK file" or "FAIL file: reason". Exit 1 when one fails.
 *
 * <p>One exception, decided by the user on 2026-12-16 (ADR 0006, "write current codes"): erpl_edi writes the codes of
 * the EN 16931 code lists, which it checks when it completes the invoice, even where the directory is older. D96A and
 * D01B lack many of them (4461 payment means 58, 5189 allowance reason 95, 4451 note subjects, ...), so the six
 * elements filled from those lists get a code the directory lists before validating, and the output says which values
 * were swapped: 1001 (BGM), 4451 (FTX), 4461 (PAI), 5305 (TAX), 5189 and 7161 (ALC). Nothing else is changed, and a
 * value is swapped only if the file fails with it: each swapped value is put back once and kept when the file still
 * passes, so the note names exactly the codes the directory does not list.
 *
 * <p>Usage: java -cp "classes:lib/*" oracle.Check d96a|d01b file...
 */
public class Check {
    /** tag, element, component, substitute: the elements whose codes come from the EN 16931 lists */
    private static final String[][] CURRENT_CODES = {
        {"BGM", "0", "0", "380"}, {"FTX", "0", "0", "AAI"}, {"PAI", "0", "2", "30"},
        {"TAX", "5", "0", "S"}, {"ALC", "1", "1", "1"}, {"ALC", "4", "0", "AA"},
    };

    /** Splits on `sep` where it is not released by '?'. */
    static List<String> split(String text, char sep) {
        List<String> out = new ArrayList<>();
        StringBuilder cur = new StringBuilder();
        for (int i = 0; i < text.length(); i++) {
            char c = text.charAt(i);
            if (c == '?' && i + 1 < text.length()) {
                cur.append(c).append(text.charAt(++i));
            } else if (c == sep) {
                out.add(cur.toString());
                cur.setLength(0);
            } else {
                cur.append(c);
            }
        }
        out.add(cur.toString());
        return out;
    }

    /** Swaps the codes of CURRENT_CODES; the n-th candidate is left as it is when n is in `keep`. */
    static String neutralise(String text, List<String> notes, java.util.Set<Integer> keep) {
        if (!text.startsWith("UNA:+.? '")) {
            return text; // our writer always sends this UNA; anything else is validated as it is
        }
        String head = text.substring(0, 9);
        List<String> segments = split(text.substring(9), '\'');
        for (int s = 0; s < segments.size(); s++) {
            List<String> elements = split(segments.get(s), '+');
            boolean changed = false;
            for (String[] rule : CURRENT_CODES) {
                int e = Integer.parseInt(rule[1]) + 1, c = Integer.parseInt(rule[2]);
                if (!elements.get(0).equals(rule[0]) || elements.size() <= e) {
                    continue;
                }
                List<String> components = split(elements.get(e), ':');
                if (components.size() <= c || components.get(c).isEmpty() || components.get(c).equals(rule[3])) {
                    continue;
                }
                notes.add(rule[0] + " " + components.get(c));
                if (keep.contains(notes.size() - 1)) {
                    continue;
                }
                components.set(c, rule[3]);
                elements.set(e, String.join(":", components));
                changed = true;
            }
            if (changed) {
                segments.set(s, String.join("+", elements));
            }
        }
        return head + String.join("'", segments);
    }

    /** null when the interchange validates against the directory, else why not. */
    static String validate(Smooks smooks, String text, String dir) {
        try {
            StringSink sink = new StringSink();
            smooks.filterSource(new StreamSource(new ByteArrayInputStream(text.getBytes(StandardCharsets.ISO_8859_1))), sink);
            String xml = sink.getResult();
            // A message that does not fit the directory's structure is parsed into BadMessage, not refused.
            int badAt = xml.indexOf("BadMessage");
            if (badAt < 0) {
                return null;
            }
            int seg = xml.indexOf("<Name>", badAt);
            String first = seg < 0 ? "?" : xml.substring(seg + 6, xml.indexOf("</Name>", seg));
            return "the message does not fit the " + dir + " INVOIC structure (BadMessage, first segment not placed: "
                    + first + ")";
        } catch (Exception e) {
            Throwable t = e;
            while (t.getCause() != null) {
                t = t.getCause();
            }
            return String.valueOf(t.getMessage());
        }
    }

    public static void main(String[] args) throws Exception {
        String dir = args[0];
        String cfg = "<smooks-resource-list xmlns=\"https://www.smooks.org/xsd/smooks-2.0.xsd\" "
                + "xmlns:edifact=\"https://www.smooks.org/xsd/smooks/edifact-2.0.xsd\">"
                + "<edifact:parser schemaUri=\"/" + dir + "/EDIFACT-Messages.dfdl.xsd\" validationMode=\"Full\">"
                + "<edifact:messageTypes><edifact:messageType>INVOIC</edifact:messageType></edifact:messageTypes>"
                + "</edifact:parser></smooks-resource-list>";
        int bad = 0;
        try (Smooks smooks = new Smooks(new ByteArrayInputStream(cfg.getBytes(StandardCharsets.UTF_8)))) {
            for (int i = 1; i < args.length; i++) {
                String text = new String(Files.readAllBytes(Path.of(args[i])), StandardCharsets.ISO_8859_1);
                List<String> notes = new ArrayList<>();
                String failure = validate(smooks, neutralise(text, notes, new java.util.HashSet<>()), dir);
                if (failure != null) {
                    bad++;
                    System.out.println("FAIL " + args[i] + ": " + failure);
                    continue;
                }
                java.util.Set<Integer> valid = new java.util.HashSet<>();
                for (int k = 0; k < notes.size(); k++) {
                    java.util.Set<Integer> trial = new java.util.HashSet<>(valid);
                    trial.add(k);
                    if (validate(smooks, neutralise(text, new ArrayList<>(), trial), dir) == null) {
                        valid.add(k);
                    }
                }
                List<String> unlisted = new ArrayList<>();
                for (int k = 0; k < notes.size(); k++) {
                    if (!valid.contains(k)) {
                        unlisted.add(notes.get(k));
                    }
                }
                System.out.println("OK " + args[i] + (unlisted.isEmpty() ? ""
                        : " (EN 16931 codes " + dir + " does not list: " + String.join(", ", unlisted) + ")"));
            }
        }
        System.exit(bad == 0 ? 0 : 1);
    }
}
