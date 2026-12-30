use std::time::Duration;

use anyhow::{Context, Result, ensure};
use futures_util::{StreamExt, stream};
use serde::{Serialize, de::DeserializeOwned};
use zbus::{Connection, DynamicType, OwnedObjectPath, OwnedVariant, Type};

use super::{Part, Rect};

const ACCESSIBLE: &str = "org.a11y.atspi.Accessible";
const TEXT: &str = "org.a11y.atspi.Text";
const PROPERTIES: &str = "org.freedesktop.DBus.Properties";
const SHOWING: u32 = 1 << 25;
const PASSWORD: u32 = 40;
const PARALLEL: usize = 12;
const LIMIT: usize = 400;
const MAX_LINES: usize = 40;
const MAX_CHARS: i32 = 200;
type Object = (String, OwnedObjectPath);

async fn call<T: DeserializeOwned + Type>(
    bus: &Connection,
    object: &Object,
    interface: &str,
    method: &str,
    args: &(impl Serialize + DynamicType),
) -> Result<T> {
    let reply = bus.call_method(Some(object.0.as_str()), object.1.as_str(), Some(interface), method, args).await?;
    Ok(reply.body().deserialize()?)
}

async fn connect() -> Result<Connection> {
    let session = Connection::session().await?;
    let launcher = ("org.a11y.Bus".into(), "/org/a11y/bus".try_into()?);
    let enabled: OwnedVariant = call(&session, &launcher, PROPERTIES, "Get", &("org.a11y.Status", "IsEnabled")).await?;
    ensure!(bool::try_from(enabled)?, "accessibility disabled");
    let address: String = call(&session, &launcher, "org.a11y.Bus", "GetAddress", &()).await?;
    Ok(zbus::connection::Builder::address(address.as_str()).build().await?)
}

async fn children(bus: &Connection, object: &Object) -> Result<Vec<Object>> {
    call(bus, object, ACCESSIBLE, "GetChildren", &()).await
}

async fn name(bus: &Connection, object: &Object) -> Result<String> {
    let value: OwnedVariant = call(bus, object, PROPERTIES, "Get", &(ACCESSIBLE, "Name")).await?;
    Ok(String::try_from(value)?)
}

async fn state(bus: &Connection, object: &Object) -> Result<u32> {
    let words: Vec<u32> = call(bus, object, ACCESSIBLE, "GetState", &()).await?;
    words.first().copied().context("missing AT-SPI state")
}

fn available<T>(result: Result<T>) -> Option<T> {
    result.inspect_err(|e| log::debug!("skipping unavailable AT-SPI object: {e}")).ok()
}

async fn window(bus: &Connection, pid: u32, title: &str, remaining: &mut usize) -> Result<Object> {
    let root = ("org.a11y.atspi.Registry".into(), "/org/a11y/atspi/accessible/root".try_into()?);
    let apps = children(bus, &root).await?;
    *remaining = remaining.checked_sub(apps.len()).context("too many apps")?;
    let daemon = zbus::fdo::DBusProxy::new(bus).await?;
    let mut apps = stream::iter(apps)
        .map(|app| {
            let daemon = &daemon;
            async move {
                let owner = daemon.get_connection_unix_process_id(app.0.as_str().try_into()?).await?;
                if owner == pid { children(bus, &app).await } else { Ok(Vec::new()) }
            }
        })
        .buffered(PARALLEL);
    let mut windows = Vec::new();
    while let Some(result) = apps.next().await {
        if let Some(list) = available(result) {
            *remaining = remaining.checked_sub(list.len()).context("too many windows")?;
            windows.extend(list);
        }
    }
    let mut candidates = stream::iter(windows)
        .map(|object| async move {
            let (label, bits) = tokio::try_join!(name(bus, &object), state(bus, &object))?;
            anyhow::Ok((object, label, bits))
        })
        .buffered(PARALLEL);
    let mut found = None;
    while let Some(result) = candidates.next().await {
        if let Some((object, label, bits)) = available(result)
            && label == title
            && bits & SHOWING != 0
        {
            ensure!(found.is_none(), "ambiguous window");
            found = Some(object);
        }
    }
    found.context("no matching window")
}

struct Node {
    rect: Rect,
    line: Option<Content>,
    children: Vec<Object>,
}

enum Content {
    Text(String),
    Picture(String),
    Document { fallback: String, rows: Vec<(usize, String)> },
}

async fn character_count(bus: &Connection, object: &Object) -> Result<i32> {
    match call::<OwnedVariant>(bus, object, PROPERTIES, "Get", &(TEXT, "CharacterCount")).await {
        Ok(count) => Ok(count.try_into()?),
        Err(error) => {
            log::debug!("AT-SPI CharacterCount property unavailable: {error}, trying GetCharacterCount");
            call(bus, object, TEXT, "GetCharacterCount", &()).await
        }
    }
}

async fn visible_rows(bus: &Connection, object: &Object, rect: Rect, part: Rect, limit: usize) -> Result<Vec<String>> {
    let x = i32::try_from(rect.x.max(part.x))?;
    let top = i32::try_from(rect.y.max(part.y))?;
    let bottom = i32::try_from(rect.bottom().min(part.bottom()))?;
    let height = usize::try_from(bottom - top)?;
    let step = height.div_ceil(2 * MAX_LINES).max(1);
    let mut offsets = stream::iter((top..bottom - 1).step_by(step).chain([bottom - 1]))
        .map(|y| async move { call::<i32>(bus, object, TEXT, "GetOffsetAtPoint", &(x, y, 1_u32)).await })
        .buffered(PARALLEL);
    let mut rows = Vec::new();
    let mut previous = 0..0;
    while let Some(offset) = offsets.next().await {
        let offset = offset?;
        if offset < 0 || previous.contains(&offset) {
            continue;
        }
        let (line, start, end): (String, i32, i32) =
            call(bus, object, TEXT, "GetStringAtOffset", &(offset, 3_u32)).await?;
        previous = start..end;
        if !line.trim().is_empty() {
            rows.push(line.trim().chars().take(MAX_CHARS as usize).collect());
            if rows.len() == limit {
                break;
            }
        }
    }
    Ok(rows)
}

async fn inspect(bus: &Connection, object: Object, parts: &[Part]) -> Result<Option<Node>> {
    let bits = state(bus, &object).await?;
    if bits & SHOWING == 0 {
        return Ok(None);
    }
    let (x, y, width, height): (i32, i32, i32, i32) =
        call(bus, &object, "org.a11y.atspi.Component", "GetExtents", &1_u32).await?;
    if width <= 0 || height <= 0 {
        return Ok(None);
    }
    let rect = Rect { x: x.into(), y: y.into(), width: width.try_into()?, height: height.try_into()? };
    if !parts.iter().any(|p| p.rect.intersects(rect)) {
        return Ok(None);
    }
    let role: u32 = call(bus, &object, ACCESSIBLE, "GetRole", &()).await?;
    let bounds = format!("{x},{y} {width}x{height}");
    if role == PASSWORD {
        return Ok(Some(Node {
            rect,
            line: Some(Content::Text(format!("password field {bounds}"))),
            children: Vec::new(),
        }));
    }
    let (children, role, interfaces) = tokio::try_join!(
        children(bus, &object),
        call::<String>(bus, &object, ACCESSIBLE, "GetRoleName", &()),
        call::<Vec<String>>(bus, &object, ACCESSIBLE, "GetInterfaces", &())
    )?;
    let role = match role.as_str() {
        "push button" => "button",
        "panel" | "frame" | "window" | "dialog" | "list" | "menu" | "scroll pane" | "page tab list" | "filler"
        | "section" | "grouping" | "tool bar" | "menu bar" | "split pane" => {
            return Ok(Some(Node { rect, line: None, children }));
        }
        other => other,
    };
    let describe = |label: &str| {
        let text: String = label.trim().chars().take(MAX_CHARS as usize).collect();
        let mut line = if text.is_empty() { format!("{role} {bounds}") } else { format!("{role} {text:?} {bounds}") };
        for (active, flag) in [
            (bits & (1 << 12) != 0, " focused"),
            (bits & (1 << 4) != 0, " checked"),
            (bits & (1 << 23) != 0, " selected"),
            (bits & (1 << 8) == 0, " disabled"),
            (bits & (1 << 10) != 0, " expanded"),
        ] {
            if active {
                line.push_str(flag);
            }
        }
        line
    };
    let visual =
        matches!(role, "image" | "icon" | "canvas" | "drawing area" | "animation" | "video" | "chart" | "terminal");
    let mut label = String::new();
    if !visual && interfaces.iter().any(|i| i == TEXT) {
        let count = available(character_count(bus, &object).await);
        if count.is_none_or(|n| n <= MAX_CHARS) {
            label = call(bus, &object, TEXT, "GetText", &(0_i32, MAX_CHARS)).await?;
        }
        if count.is_some_and(|n| n > MAX_CHARS) || (count.is_none() && label.chars().count() >= MAX_CHARS as usize) {
            let mut rows = Vec::new();
            for (index, part) in parts.iter().enumerate().filter(|(_, p)| p.rect.intersects(rect)) {
                if let Some(lines) =
                    available(visible_rows(bus, &object, rect, part.rect, MAX_LINES - rows.len()).await)
                {
                    rows.extend(lines.iter().map(|s| (index, describe(s))));
                }
                if rows.len() == MAX_LINES {
                    break;
                }
            }
            let fallback = describe(&available(name(bus, &object).await).unwrap_or_default());
            let line = Some(Content::Document { fallback, rows });
            return Ok(Some(Node { rect, line, children }));
        }
    }
    if label.trim().is_empty() {
        label = name(bus, &object).await?;
    }
    let line = if visual {
        Some(Content::Picture(describe(&label)))
    } else {
        (!label.trim().is_empty()).then(|| Content::Text(describe(&label)))
    };
    Ok(Some(Node { rect, line, children }))
}

async fn lines(pid: u32, title: &str, parts: &[Part]) -> Result<Vec<(Rect, Content)>> {
    let bus = connect().await?;
    let mut remaining = LIMIT - 1;
    let root = window(&bus, pid, title, &mut remaining).await?;
    let mut level: Vec<_> = children(&bus, &root).await?.into_iter().take(remaining).map(|o| (None, o)).collect();
    let mut nodes = Vec::new();
    let bus = &bus;
    while !level.is_empty() {
        remaining -= level.len();
        let mut batch = stream::iter(level)
            .map(|(parent, object)| async move { (parent, available(inspect(bus, object, parts).await).flatten()) })
            .buffered(PARALLEL);
        level = Vec::new();
        while let Some((parent, node)) = batch.next().await {
            if let Some(node) = node {
                let index = nodes.len();
                nodes.push((parent, node.rect, node.line));
                level.extend(node.children.into_iter().take(remaining - level.len()).map(|o| (Some(index), o)));
            }
        }
    }
    let mut hidden = vec![false; nodes.len()];
    let mut result = Vec::new();
    for (index, (parent, rect, line)) in nodes.into_iter().enumerate().rev() {
        if let Some(parent) = parent
            && (hidden[index] || line.is_some())
        {
            hidden[parent] = true;
        }
        if (!hidden[index] || !matches!(line, Some(Content::Text(_))))
            && let Some(line) = line
        {
            result.push((rect, line));
        }
    }
    result.reverse();
    Ok(result)
}

pub async fn read(pid: u32, title: &str, parts: &mut [Part]) {
    let result = tokio::time::timeout(Duration::from_millis(300), lines(pid, title, parts)).await;
    let lines = match result {
        Ok(Ok(lines)) => lines,
        Ok(Err(e)) => return log::debug!("AT-SPI unavailable: {e}"),
        Err(_) => return log::debug!("AT-SPI timed out"),
    };
    let mut remaining = MAX_LINES;
    for (index, part) in parts.iter_mut().enumerate() {
        for (_, content) in lines.iter().filter(|(r, _)| part.rect.intersects(*r)) {
            if part.text.len() == remaining {
                part.needs_picture = true;
                break;
            }
            match content {
                Content::Text(line) => part.text.push(line.clone()),
                Content::Picture(label) => {
                    part.text.push(label.clone());
                    part.needs_picture = true;
                }
                Content::Document { fallback, rows } => {
                    let before = part.text.len();
                    part.text.extend(
                        rows.iter().filter(|(i, _)| *i == index).take(remaining - before).map(|(_, s)| s.clone()),
                    );
                    if part.text.len() == before {
                        part.text.push(fallback.clone());
                        part.needs_picture = true;
                    }
                }
            }
        }
        remaining -= part.text.len();
    }
}
