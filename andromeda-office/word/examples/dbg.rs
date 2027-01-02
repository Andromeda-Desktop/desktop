use andromeda_word::{Word,load_fonts};
fn main(){ load_fonts(); let a:Vec<String>=std::env::args().collect(); let w=Word::open(&std::fs::read(&a[1]).unwrap(),None).unwrap();
 for d in w.raw(a[2].parse().unwrap()).iter().take(a[3].parse().unwrap()){ let s=format!("{d:?}"); println!("{}",s.chars().take(260).collect::<String>()); } }
