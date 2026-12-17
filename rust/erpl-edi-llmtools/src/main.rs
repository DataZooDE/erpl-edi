//! erpl-edi-llmtools: dev-only helpers for the LLM test set (ADR 0010). Not shipped.
//!
//!   erpl-edi-llmtools strip <in.pdf> <out.pdf>
//!
//! Exit codes: 0 done, 1 the input could not be stripped (unreadable, encrypted, no e-invoice), 2 usage.

use std::process::ExitCode;

use erpl_edi_llmtools::{strip, XmpOutcome};

const USAGE: &str = "usage: erpl-edi-llmtools strip <in.pdf> <out.pdf>";

fn main() -> ExitCode {
    let args: Vec<String> = std::env::args().skip(1).collect();
    match args.iter().map(String::as_str).collect::<Vec<_>>().as_slice() {
        ["strip", input, output] => {
            let bytes = match std::fs::read(input) {
                Ok(b) => b,
                Err(e) => {
                    eprintln!("erpl-edi-llmtools: cannot read {input}: {e}");
                    return ExitCode::from(1);
                }
            };
            let (pdf, report) = match strip(&bytes) {
                Ok(r) => r,
                Err(e) => {
                    eprintln!("erpl-edi-llmtools: {input}: {e}");
                    return ExitCode::from(1);
                }
            };
            if let Err(e) = std::fs::write(output, &pdf) {
                eprintln!("erpl-edi-llmtools: cannot write {output}: {e}");
                return ExitCode::from(1);
            }
            eprintln!("removed: {}", report.removed.join(", "));
            match &report.xmp {
                XmpOutcome::Untouched => eprintln!("xmp: no e-invoice schema"),
                XmpOutcome::Stripped => eprintln!("xmp: e-invoice schema and properties removed"),
                XmpOutcome::Kept(why) => eprintln!("xmp: KEPT as it was ({why})"),
            }
            eprintln!("pruned objects: {}", report.pruned);
            ExitCode::SUCCESS
        }
        _ => {
            eprintln!("{USAGE}");
            ExitCode::from(2)
        }
    }
}
