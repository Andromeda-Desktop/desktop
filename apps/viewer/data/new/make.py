#!/usr/bin/env python3
"""Usage: make.py <folder> <name>... Writes the Word files that a new document starts from: <folder>/<name>.docx.

They are made here, and not kept as files, so that a change to one can be read. Only what Word itself would write for
such a page is in them: styles, a list, a table, tabs. Square brackets mark what the person fills in.
"""

import sys
import zipfile
from pathlib import Path
from xml.sax.saxutils import escape

W = "http://schemas.openxmlformats.org/wordprocessingml/2006/main"
R = "http://schemas.openxmlformats.org/officeDocument/2006/relationships"
HEAD = '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>\n'
OFFICE = "application/vnd.openxmlformats-officedocument.wordprocessingml"
INK = "1F3A5F"
GREY = "5F6368"
LINE = "C9CED6"


def props(**p):
    """Run properties, in the order the format asks for."""
    out = ""
    if "font" in p:
        out += f'<w:rFonts w:ascii="{p["font"]}" w:hAnsi="{p["font"]}"/>'
    out += "<w:b/><w:bCs/>" if p.get("bold") else ""
    out += "<w:caps/>" if p.get("caps") else ""
    out += f'<w:color w:val="{p["color"]}"/>' if "color" in p else ""
    out += f'<w:spacing w:val="{p["apart"]}"/>' if "apart" in p else ""
    out += f'<w:sz w:val="{p["size"] * 2:g}"/><w:szCs w:val="{p["size"] * 2:g}"/>' if "size" in p else ""
    return f"<w:rPr>{out}</w:rPr>" if out else ""


def run(text, **p):
    parts = text.split("\t")
    return f'<w:r>{props(**p)}' + "<w:tab/>".join(f'<w:t xml:space="preserve">{escape(t)}</w:t>' if t else "" for t in parts) + "</w:r>"


def para(*runs, style=None, align=None, before=None, after=None, tabs=(), rule=False, item=None):
    runs = [run(r) if isinstance(r, str) and not r.startswith("<w:") else r for r in runs]
    p = f'<w:pStyle w:val="{style}"/>' if style else ""
    p += f'<w:numPr><w:ilvl w:val="0"/><w:numId w:val="{item}"/></w:numPr>' if item else ""
    p += f'<w:pBdr><w:bottom w:val="single" w:sz="6" w:space="6" w:color="{LINE}"/></w:pBdr>' if rule else ""
    p += "<w:tabs>" + "".join(f'<w:tab w:val="{kind}" w:pos="{at}"/>' for kind, at in tabs) + "</w:tabs>" if tabs else ""
    if before is not None or after is not None:
        p += "<w:spacing" + (f' w:before="{before * 20}"' if before is not None else "") + (f' w:after="{after * 20}"' if after is not None else "") + "/>"
    p += f'<w:jc w:val="{align}"/>' if align else ""
    return f"<w:p>{f'<w:pPr>{p}</w:pPr>' if p else ''}{''.join(runs)}</w:p>"


def table(widths, rows):
    """The first row is its head."""
    edge = "".join(f'<w:{side} w:val="single" w:sz="4" w:space="0" w:color="{LINE}"/>' for side in ("top", "left", "bottom", "right", "insideH", "insideV"))
    out = f'<w:tbl><w:tblPr><w:tblW w:w="{sum(widths)}" w:type="dxa"/><w:tblBorders>{edge}</w:tblBorders><w:tblLayout w:type="fixed"/>'
    out += '<w:tblCellMar><w:top w:w="60" w:type="dxa"/><w:left w:w="100" w:type="dxa"/><w:bottom w:w="60" w:type="dxa"/><w:right w:w="100" w:type="dxa"/></w:tblCellMar></w:tblPr>'
    out += "<w:tblGrid>" + "".join(f'<w:gridCol w:w="{w}"/>' for w in widths) + "</w:tblGrid>"
    for number, row in enumerate(rows):
        out += "<w:tr>" + ("<w:trPr><w:tblHeader/></w:trPr>" if number == 0 else "")
        for width, cell in zip(widths, row):
            shade = '<w:shd w:val="clear" w:color="auto" w:fill="EEF2F8"/>' if number == 0 else ""
            out += f'<w:tc><w:tcPr><w:tcW w:w="{width}" w:type="dxa"/>{shade}</w:tcPr>{para(run(cell, bold=number == 0), after=0)}</w:tc>'
        out += "</w:tr>"
    return out + "</w:tbl>"


def styles(size, language):
    def style(name, title, based, following, p, r, outline=None):
        level = f'<w:outlineLvl w:val="{outline}"/>' if outline is not None else ""
        return (
            f'<w:style w:type="paragraph" w:styleId="{name}"><w:name w:val="{title}"/><w:basedOn w:val="{based}"/>'
            f'<w:next w:val="{following}"/><w:qFormat/><w:pPr>{p}{level}</w:pPr>{r}</w:style>'
        )

    keep = '<w:keepNext/><w:keepLines/>'
    return (
        f'{HEAD}<w:styles xmlns:w="{W}"><w:docDefaults><w:rPrDefault><w:rPr>'
        '<w:rFonts w:ascii="Noto Sans" w:hAnsi="Noto Sans" w:eastAsia="Noto Sans" w:cs="Noto Sans Devanagari"/>'
        f'<w:sz w:val="{size * 2:g}"/><w:szCs w:val="{size * 2:g}"/><w:lang w:val="{language}" w:bidi="ne-NP"/>'
        '</w:rPr></w:rPrDefault><w:pPrDefault><w:pPr><w:spacing w:after="160" w:line="276" w:lineRule="auto"/></w:pPr></w:pPrDefault></w:docDefaults>'
        '<w:style w:type="paragraph" w:default="1" w:styleId="Normal"><w:name w:val="Normal"/><w:qFormat/></w:style>'
        '<w:style w:type="character" w:default="1" w:styleId="DefaultParagraphFont"><w:name w:val="Default Paragraph Font"/></w:style>'
        '<w:style w:type="table" w:default="1" w:styleId="TableNormal"><w:name w:val="Normal Table"/><w:tblPr><w:tblInd w:w="0" w:type="dxa"/>'
        '<w:tblCellMar><w:top w:w="0" w:type="dxa"/><w:left w:w="108" w:type="dxa"/><w:bottom w:w="0" w:type="dxa"/><w:right w:w="108" w:type="dxa"/></w:tblCellMar></w:tblPr></w:style>'
        + style("Title", "Title", "Normal", "Normal", '<w:spacing w:after="120" w:line="240" w:lineRule="auto"/>', props(size=26, color=INK))
        + style("Subtitle", "Subtitle", "Normal", "Normal", '<w:spacing w:after="320"/>', props(size=13, color=GREY))
        + style("Heading1", "heading 1", "Normal", "Normal", f'{keep}<w:spacing w:before="360" w:after="120"/>', props(bold=True, size=16, color=INK), 0)
        + style("Heading2", "heading 2", "Normal", "Normal", f'{keep}<w:spacing w:before="240" w:after="80"/>', props(bold=True, size=13, color=INK), 1)
        + style("Heading3", "heading 3", "Normal", "Normal", f'{keep}<w:spacing w:before="200" w:after="60"/>', props(bold=True, size=11.5, color=GREY), 2)
        + style("ListParagraph", "List Paragraph", "Normal", "ListParagraph", '<w:spacing w:after="60"/><w:ind w:left="720"/><w:contextualSpacing/>', "")
        + "</w:styles>"
    )


def lists():
    def level(kind, text):
        return (
            f'<w:lvl w:ilvl="0"><w:start w:val="1"/><w:numFmt w:val="{kind}"/><w:lvlText w:val="{text}"/><w:lvlJc w:val="left"/>'
            '<w:pPr><w:ind w:left="567" w:hanging="340"/></w:pPr></w:lvl>'
        )

    kinds = [("bullet", "•"), ("decimal", "%1."), ("bullet", "☐")]
    out = f'{HEAD}<w:numbering xmlns:w="{W}">'
    out += "".join(f'<w:abstractNum w:abstractNumId="{i}"><w:multiLevelType w:val="hybridMultilevel"/>{level(*k)}</w:abstractNum>' for i, k in enumerate(kinds))
    out += "".join(f'<w:num w:numId="{i + 1}"><w:abstractNumId w:val="{i}"/></w:num>' for i in range(len(kinds)))
    return out + "</w:numbering>"


BULLET, NUMBER, BOX = 1, 2, 3
RIGHT = (("right", 9070),)


def document():
    return [para()]


def letter():
    return [
        para(run("[Your name]", bold=True, size=16, color=INK), after=2),
        para(run("[Street and number], [Town]   ·   [Phone]   ·   [Email]", size=9.5, color=GREY), after=28, rule=True),
        para("[Date]", after=18),
        para("[Name of the person]", after=0),
        para("[Office or company]", after=0),
        para("[Town]", after=18),
        para(run("Subject: [what the letter is about]", bold=True), after=14),
        para("Dear [name],"),
        para("[Say in the first sentence what you ask for or tell.]"),
        para("[Then the reasons, and the dates and numbers the reader needs.]"),
        para("[Close with what should happen next, and by when.]", after=18),
        para("Yours sincerely,", after=40),
        para("[Your name]", after=0),
    ]


def application():
    return [
        para("मिति: [२०८३/०९/१८]", align="right", after=18),
        para("श्रीमान् [प्रमुख] ज्यू,", after=0),
        para("[कार्यालयको नाम],", after=0),
        para("[ठेगाना]।", after=22),
        para(run("विषय: [निवेदनको विषय] सम्बन्धमा।", bold=True), align="center", after=20),
        para("महोदय,"),
        para("उपर्युक्त विषयमा म [तपाईंको नाम], [ठेगाना] निवासीले [के चाहिएको हो, एक वाक्यमा लेख्नुहोस्]।", align="both"),
        para("[कारण र आवश्यक विवरण यहाँ लेख्नुहोस्।] त्यसैले आवश्यक प्रक्रिया अगाडि बढाइदिनुहुन विनम्र अनुरोध गर्दछु।", align="both", after=18),
        para(run("संलग्न कागजात:", bold=True), after=4),
        para("[नागरिकताको प्रतिलिपि]", style="ListParagraph", item=NUMBER),
        para("[अन्य कागजात]", style="ListParagraph", item=NUMBER, after=34),
        para("\tनिवेदक", tabs=(("left", 6000),), after=22),
        para("\tदस्तखत: ……………………", tabs=(("left", 6000),), after=2),
        para("\tनाम: [तपाईंको नाम]", tabs=(("left", 6000),), after=2),
        para("\tसम्पर्क: [फोन]", tabs=(("left", 6000),), after=0),
    ]


def report():
    return [
        para(run("REPORT", bold=True, size=10, color=GREY, apart=40), after=6),
        para("[Title of the report]", style="Title"),
        para("[Who wrote it]   ·   [Date]", style="Subtitle", rule=True),
        para("Summary", style="Heading1"),
        para("[What was found and what you recommend, in three sentences. Many people read only this.]"),
        para("What we looked at", style="Heading1"),
        para("[The question, and how it was answered.]"),
        para("What we found", style="Heading1"),
        table([3600, 1820, 1820, 1830], [["Part", "Before", "Now", "Change"], ["[First]", "", "", ""], ["[Second]", "", "", ""]]),
        para("What to do next", style="Heading1"),
        para("[The first step, who takes it and by when]", style="ListParagraph", item=NUMBER),
        para("[The second step]", style="ListParagraph", item=NUMBER),
    ]


def minutes():
    return [
        para("[Name of the meeting]", style="Title"),
        para("[Date], [time]   ·   [Place]", style="Subtitle", rule=True),
        para(run("Present: ", bold=True), "[names]", after=2),
        para(run("Absent: ", bold=True), "[names]", after=2),
        para(run("Notes by: ", bold=True), "[name]"),
        para("What we decided", style="Heading1"),
        para("[The decision, in one sentence]", style="ListParagraph", item=NUMBER),
        para("[The next one]", style="ListParagraph", item=NUMBER),
        para("Who does what", style="Heading1"),
        table([4800, 2400, 1870], [["Task", "Who", "By when"], ["[Task]", "", ""], ["[Task]", "", ""], ["", "", ""]]),
        para("What we talked about", style="Heading1"),
        para("[Topic: the points that matter later]", style="ListParagraph", item=BULLET),
        para("[Topic]", style="ListParagraph", item=BULLET),
    ]


def cv():
    def job(what, when, *lines):
        return [para(run(what, bold=True), run("\t" + when, color=GREY), tabs=RIGHT, after=3), *(para(line, style="ListParagraph", item=BULLET) for line in lines)]

    return [
        para("[Your name]", style="Title", after=2),
        para("[What you do]   ·   [Town]   ·   [Phone]   ·   [Email]", style="Subtitle", after=8, rule=True),
        para("[Two sentences: what you are good at, and what you look for.]"),
        para("Work", style="Heading1"),
        *job("[Job], [company]", "[2024 to now]", "[What you did and what came of it, with a number]", "[One more]"),
        *job("[Job], [company]", "[2021 to 2024]", "[What you did]"),
        para("Education", style="Heading1"),
        *job("[Degree], [school]", "[2021]"),
        para("Skills and languages", style="Heading1"),
        para("[Nepali, English]   ·   [tools you know well]"),
    ]


KINDS = {"document": document, "letter": letter, "application": application, "report": report, "minutes": minutes, "cv": cv}


def write(path, name):
    nepali = name == "application"
    body = "".join(KINDS[name]())
    page = '<w:sectPr><w:pgSz w:w="11906" w:h="16838"/><w:pgMar w:top="1418" w:right="1418" w:bottom="1418" w:left="1418" w:header="709" w:footer="709" w:gutter="0"/></w:sectPr>'
    relation = "http://schemas.openxmlformats.org/officeDocument/2006/relationships"
    parts = {
        "[Content_Types].xml": f'{HEAD}<Types xmlns="http://schemas.openxmlformats.org/package/2006/content-types">'
        '<Default Extension="rels" ContentType="application/vnd.openxmlformats-package.relationships+xml"/><Default Extension="xml" ContentType="application/xml"/>'
        f'<Override PartName="/word/document.xml" ContentType="{OFFICE}.document.main+xml"/><Override PartName="/word/styles.xml" ContentType="{OFFICE}.styles+xml"/>'
        f'<Override PartName="/word/numbering.xml" ContentType="{OFFICE}.numbering+xml"/></Types>',
        "_rels/.rels": f'{HEAD}<Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships">'
        f'<Relationship Id="rId1" Type="{relation}/officeDocument" Target="word/document.xml"/></Relationships>',
        "word/_rels/document.xml.rels": f'{HEAD}<Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships">'
        f'<Relationship Id="rId1" Type="{relation}/styles" Target="styles.xml"/><Relationship Id="rId2" Type="{relation}/numbering" Target="numbering.xml"/></Relationships>',
        "word/document.xml": f'{HEAD}<w:document xmlns:w="{W}" xmlns:r="{R}"><w:body>{body}{page}</w:body></w:document>',
        "word/styles.xml": styles(12 if nepali else 11, "ne-NP" if nepali else "en-US"),
        "word/numbering.xml": lists(),
    }
    with zipfile.ZipFile(path, "w") as out:
        for part, text in parts.items():
            # The same bytes at every build.
            entry = zipfile.ZipInfo(part, (2026, 1, 1, 0, 0, 0))
            entry.compress_type = zipfile.ZIP_DEFLATED
            entry.external_attr = 0o644 << 16
            out.writestr(entry, text)


if __name__ == "__main__":
    folder = Path(sys.argv[1])
    for kind in sys.argv[2:]:
        write(folder / f"{kind}.docx", kind)
