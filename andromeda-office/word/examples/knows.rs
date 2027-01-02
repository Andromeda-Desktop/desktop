//! `knows FILE...`: of how many paragraphs the file and the model say the same.
use andromeda_word::source::Source;
fn main() {
    let (mut all, mut good) = (0, 0);
    for file in std::env::args().skip(1) {
        let bytes = std::fs::read(&file).unwrap();
        let Some(source) = Source::open(&bytes) else { println!("no source {file}"); continue };
        let Ok(doc) = wordcraft_docx::read(&bytes) else { continue };
        for path in doc.para_paths(wordcraft_doc::StoryRef::Body) {
            let Some(p) = doc.para(wordcraft_doc::StoryRef::Body, &path) else { continue };
            all += 1;
            if source.knows(p.nth, &p.text) { good += 1; } else { println!("{file} {} {:?}", p.nth, p.text.chars().take(90).collect::<String>()); }
        }
    }
    println!("{good} of {all}");
}
