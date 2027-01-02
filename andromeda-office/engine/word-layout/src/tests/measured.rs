//! Rules measured in Word's own pages, each in the smallest document that shows it.

use crate::{Arc, Block, Document, LayoutCache, LayoutOptions, ParaLayout, Placed, layout};
use wordcraft_doc::props::{Border, Borders, CharProps, FitText, HeightRule, LineSpacing, TextAlignment, VMerge};
use wordcraft_doc::para::{Anchor, Float, Wrap};
use wordcraft_doc::{Paragraph, Pos, Table, para_block};

fn lay(d: &Document) -> crate::DocLayout {
    layout(d, &mut LayoutCache::new(), &LayoutOptions::default())
}

/// The body's paragraphs on a page with their tops, in the order they are placed.
fn paras(l: &crate::DocLayout, page: usize) -> Vec<(f32, Arc<ParaLayout>)> {
    l.pages[page].items.iter().filter_map(|i| if let Placed::Lines { y, para, .. } = i { Some((*y, para.clone())) } else { None }).collect()
}

fn with(text: &str, set: impl Fn(&mut Paragraph)) -> Arc<Block> {
    let mut p = Paragraph::with_text(text, Default::default());
    (p.props.space_before, p.props.space_after) = (Some(0.0), Some(0.0));
    set(&mut p);
    para_block(p)
}

fn body(blocks: Vec<Arc<Block>>) -> Document {
    let mut d = Document::from_text("");
    d.body = blocks;
    d
}

/// Where the glyphs of a line's text end, its last letter's own room included.
fn wide(p: &ParaLayout) -> f32 {
    p.clusters.iter().map(|c| c.adv).sum()
}

#[test]
fn text_fitted_to_a_width_fills_it_exactly() {
    crate::test_fonts();
    for width in [30.0, 90.0, 240.0] {
        let chr = CharProps { fit_text: Some(FitText { id: 1, width }), spacing: Some(3.0), ..Default::default() };
        let l = lay(&body(vec![para_block(Paragraph::with_text("Fitted words", chr))]));
        let (_, p) = &paras(&l, 0)[0];
        assert!((wide(p) - width).abs() < 0.05, "{} for {width}", wide(p));
    }
    // A width of nothing or no number leaves no crash and no endless text.
    for width in [0.0, f32::NAN, f32::INFINITY, -5.0] {
        let chr = CharProps { fit_text: Some(FitText { id: 1, width }), ..Default::default() };
        lay(&body(vec![para_block(Paragraph::with_text("Fitted words", chr))]));
    }
}

#[test]
fn a_rows_part_ends_with_its_text_and_the_rest_keeps_the_height_it_asks() {
    crate::test_fonts();
    let mut t = Table::new(1, 1, 300.0);
    t.rows[0].props.height = Some(150.0);
    t.rows[0].props.height_rule = HeightRule::AtLeast;
    let line = |s: &str| with(s, |p| p.props.line_spacing = Some(LineSpacing::Exactly(50.0)));
    t.rows[0].cells[0].blocks = (0..8).map(|i| line(&format!("Line {i}"))).collect();
    let filler = with("Above", |p| p.props.line_spacing = Some(LineSpacing::Exactly(420.0)));
    let l = lay(&body(vec![filler, Arc::new(Block::Table(t)), with("Below", |_| {})]));
    let cell = |page: usize| l.pages[page].items.iter().find_map(|i| if let Placed::Cell { rect, .. } = i { Some(*rect) } else { None });
    let (Some(a), Some(b)) = (cell(0), cell(1)) else { panic!("the row stands on both pages") };
    // 228 pt are left: four lines and not the 28 pt under them.
    assert!((a.h - 200.0).abs() < 2.0, "{a:?}");
    assert!((b.h - 200.0).abs() < 2.0, "{b:?}");
    let mut short = Table::new(1, 1, 300.0);
    short.rows[0].props.height = Some(150.0);
    short.rows[0].props.height_rule = HeightRule::AtLeast;
    short.rows[0].cells[0].blocks = (0..5).map(|i| line(&format!("Line {i}"))).collect();
    let filler = with("Above", |p| p.props.line_spacing = Some(LineSpacing::Exactly(420.0)));
    let l = lay(&body(vec![filler, Arc::new(Block::Table(short)), with("Below", |_| {})]));
    let cell = |page: usize| l.pages[page].items.iter().find_map(|i| if let Placed::Cell { rect, .. } = i { Some(*rect) } else { None });
    let b = cell(1).map(|r| r.h);
    assert!(b.is_none_or(|h| h >= 149.0), "what goes on is as tall as the row asks again: {b:?}");
}

#[test]
fn a_lines_pictures_and_letters_stand_as_its_text_alignment_says() {
    crate::test_fonts();
    let chr = |size: f32| CharProps { size: Some(size), ..Default::default() };
    let baseline = |align: TextAlignment| {
        let mut p = Paragraph::with_text("Large", chr(40.0));
        p.insert_text(5, "small", &chr(10.0)).unwrap();
        p.props.text_alignment = Some(align);
        let l = lay(&body(vec![para_block(p)]));
        let (_, p) = paras(&l, 0).remove(0);
        // How far the small letters are raised from the line's baseline.
        let small = p.clusters.iter().find(|c| p.styles[c.style as usize].size < 20.0).unwrap();
        p.glyphs[small.g0 as usize].dy
    };
    let (top, centre, bottom) = (baseline(TextAlignment::Top), baseline(TextAlignment::Center), baseline(TextAlignment::Baseline));
    assert!(top.abs() > centre.abs() && centre.abs() > bottom.abs() + 1.0, "{top} {centre} {bottom}");
}

#[test]
fn a_page_ends_above_a_bottom_border_but_not_above_one_no_line_draws() {
    crate::test_fonts();
    use wordcraft_doc::props::{Border, Borders};
    let bordered = |text: &str| {
        with(text, |p| {
            p.props.line_spacing = Some(LineSpacing::Exactly(20.0));
            p.props.borders = Some(Borders { bottom: Some(Border { space: 10.0, ..Border::single(1.0) }), ..Default::default() });
        })
    };
    let room = 41.0;
    let page_of = |text: &str| {
        let filler = with("Above", |p| p.props.line_spacing = Some(LineSpacing::Exactly(648.0 - room)));
        let l = lay(&body(vec![filler, bordered(text), with("After", |_| {})]));
        l.caret(&wordcraft_doc::Pos::body(1, 0)).unwrap().page
    };
    assert_eq!(page_of("One\nTwo"), 1, "the border under the second line needs 11 pt more");
    assert_eq!(page_of(&format!("One{}", wordcraft_doc::para::PAGE_BREAK)), 0, "a page break draws no border under it");
}

#[test]
fn the_caret_after_an_equation_in_pieces_stands_past_all_of_them() {
    crate::test_fonts();
    let mut d = Document::from_text("A  b");
    let math = wordcraft_doc::math::Math { nodes: wordcraft_doc::math::parse_linear("x+y=z+w"), ..Default::default() };
    let p = d.para_mut(crate::StoryRef::Body, &crate::Path::top(0)).unwrap();
    p.insert_object(2, crate::InlineObject::Equation { linear: "x+y=z+w".into(), display: false, math }, &Default::default()).unwrap();
    let l = lay(&d);
    let (_, para) = paras(&l, 0).remove(0);
    assert!(para.math_parts.len() > 1, "the equation may break at its signs");
    let (before, after) = (para.x_of(0, 2).unwrap(), para.x_of(0, 5).unwrap());
    let math = para.maths[0].1.width;
    assert!(after - before >= math - 0.5, "{before} to {after} for {math}");
}

#[test]
fn a_box_round_letters_pushes_the_text_beside_it_away() {
    crate::test_fonts();
    let of = |border: Option<Border>| {
        let mut d = body(vec![with("before boxed after", |_| ())]);
        d.format_range(&Pos::body(0, 7), &Pos::body(0, 12), &|c| c.border = border).unwrap();
        let p = paras(&lay(&d), 0)[0].1.clone();
        [7, 8, 12, 13].map(|off| p.x_of(0, off).unwrap())
    };
    let (plain, boxed) = (of(None), of(Some(Border { space: 1.0, ..Border::single(1.5) })));
    // Its line and its space before the first letter and after the last.
    for (i, more) in [0.0, 2.5, 5.0, 5.0].into_iter().enumerate() {
        assert!((boxed[i] - plain[i] - more).abs() < 0.01, "{plain:?} {boxed:?}");
    }
}

#[test]
fn hanging_by_characters_starts_the_first_line_at_the_left_indent() {
    crate::test_fonts();
    let text = "words that wrap ".repeat(20);
    let d = body(vec![with(text.trim_end(), |p| (p.props.indent_left_chars, p.props.indent_first_chars) = (Some(4.0), Some(-3.0)))]);
    let size = d.styles.resolve_char(Some("Normal"), &CharProps::default()).size;
    let p = &paras(&lay(&d), 0)[0].1;
    assert!((p.lines[0].xs[0] - 4.0 * size).abs() < 0.01 && (p.lines[1].xs[0] - 7.0 * size).abs() < 0.01, "{} {}", p.lines[0].xs[0], p.lines[1].xs[0]);
}

#[test]
fn a_table_that_opens_the_document_keeps_the_line_of_its_first_mark() {
    crate::test_fonts();
    let table = || {
        let mut t = Table::new(1, 1, 200.0);
        t.rows[0].cells[0].props.hide_mark = true;
        t.rows[0].cells[0].blocks = vec![with("", |_| ())];
        Arc::new(Block::Table(t))
    };
    let top = |blocks: Vec<Arc<Block>>| {
        let l = lay(&body(blocks));
        let all = paras(&l, 0);
        all.iter().find(|(_, p)| p.text_len == 5).unwrap().0 - 72.0
    };
    assert!(top(vec![table(), with("below", |_| ())]) > 10.0);
    let line = top(vec![with("", |_| ()), with("below", |_| ())]);
    assert!(top(vec![with("", |_| ()), table(), with("below", |_| ())]) - line < 2.0);
}

#[test]
fn a_page_break_before_a_heading_leaves_its_space_before_behind() {
    crate::test_fonts();
    let top = |keep: bool| {
        let text = format!("{}Heading", wordcraft_doc::para::PAGE_BREAK);
        let l = lay(&body(vec![
            with("before", |_| ()),
            with(&text, |p| (p.props.space_before, p.props.keep_next) = (Some(24.0), Some(keep))),
            with("after", |_| ()),
        ]));
        paras(&l, 1)[0].0
    };
    assert!((top(false) - top(true) - 24.0).abs() < 0.05, "{} {}", top(false), top(true));
}

#[test]
fn closing_spaces_go_below_an_object_they_do_not_fit_beside() {
    crate::test_fonts();
    let top = |text: &str| {
        let mut d = body(vec![with(text, |_| ()), with("below", |_| ())]);
        let width = d.last_section.text_width();
        let float = Float { wrap: Wrap::Square, v_rel: Anchor::Paragraph, ..Default::default() };
        d.insert_object(&Pos::body(0, 0), crate::tests::rect_shape(width - 30.0, 60.0, float), &Default::default()).unwrap();
        paras(&lay(&d), 0).iter().find(|(_, p)| p.text_len == 5).unwrap().0
    };
    // Spaces wider than the 30 points beside the object take the line below it, as a word does.
    assert!((top(&" ".repeat(40)) - top("Unbreakable")).abs() < 0.05);
    assert!(top("  ") < top(&" ".repeat(40)) - 10.0);
}

#[test]
fn a_non_breaking_hyphen_is_the_fonts_own() {
    crate::test_fonts();
    let line = |text: &str| {
        let l = lay(&body(vec![with(text, |_| ())]));
        let p = paras(&l, 0)[0].1.clone();
        (p.lines[0].height, wide(&p))
    };
    let ((h0, w0), (h1, w1)) = (line("19-45"), line("19\u{2011}45"));
    assert!((h0 - h1).abs() < 0.01 && (w0 - w1).abs() < 0.01, "{h0} {w0}, {h1} {w1}");
}

#[test]
fn a_row_makes_room_for_the_borders_of_a_cell_that_goes_on_through_it() {
    crate::test_fonts();
    let height = |own: bool, above: bool| {
        let mut t = Table::new(2, 2, 200.0);
        let thick = Some(Border::single(2.25));
        for (r, vmerge) in [(0, VMerge::Restart), (1, VMerge::Continue)] {
            t.rows[r].cells[0].props.vmerge = vmerge;
            t.rows[r].cells[0].props.borders =
                Some(Borders { top: thick.filter(|_| r == 1 && own), bottom: thick.filter(|_| r == 0 && above), ..Default::default() });
            t.rows[r].cells[1].blocks = vec![with("one line", |_| ())];
        }
        t.props.borders = Some(Borders::default());
        let l = lay(&body(vec![Arc::new(Block::Table(t)), with("below", |_| ())]));
        paras(&l, 0).iter().find(|(_, p)| p.text_len == 5).unwrap().0
    };
    let bare = height(false, false);
    for (own, above) in [(true, false), (false, true), (true, true)] {
        let more = height(own, above) - bare;
        // (In place of the table's own half point.)
        assert!((more - 1.75).abs() < 0.01, "{own} {above}: {more}");
    }
}

#[test]
fn bordered_paragraphs_hanging_from_one_edge_share_a_box() {
    crate::test_fonts();
    let side = Some(Border { space: 5.0, ..Border::single(0.75) });
    let boxed = Some(Borders { top: side, left: side, bottom: side, right: side, ..Default::default() });
    let gap = |left: f32, first: f32| {
        let l = lay(&body(vec![
            with("bullet", |p| (p.props.borders, p.props.indent_left, p.props.indent_first) = (boxed, Some(78.0), Some(-21.0))),
            with("under", |p| (p.props.borders, p.props.indent_left, p.props.indent_first) = (boxed, Some(left), Some(first))),
        ]));
        let all = paras(&l, 0);
        all[1].0 - all[0].0 - all[0].1.height
    };
    assert!(gap(103.5, -46.5).abs() < 0.05, "{}", gap(103.5, -46.5));
    assert!(gap(103.5, -40.0) > 5.0, "{}", gap(103.5, -40.0));
}
