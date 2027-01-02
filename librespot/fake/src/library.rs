//! The library side of the fake: lists with revisions that apply playlist4 operations for themselves, sets, the Web
//! API over the same state, named queries, the dealer and connect state.
use crate::serve::{World, flag, form, gid, fid, now, reply};
use base64::Engine;
use base64::engine::general_purpose::{STANDARD, STANDARD_NO_PAD};
use librespot_core::SpotifyId;
use librespot_protocol as p;
use p::playlist4_external::*;
use protobuf::{Message, MessageField};
use serde_json::{Value, json};
use sha1::{Digest, Sha1};
use std::collections::HashMap;
use std::io::{BufRead, BufReader, Read, Write};
use std::net::TcpStream;
use std::sync::{Arc, Mutex};

#[derive(Clone, Default, Debug)]
pub struct Row { uri: String, id: Vec<u8>, ts: i64, by: String, public: bool }
#[derive(Clone, Default)]
pub struct List { n: u32, name: String, about: String, owner: String, public: bool, rows: Vec<Row> }
impl List {
    fn revision(&self) -> Vec<u8> {
        let mut h = Sha1::new(); h.update(self.name.as_bytes()); h.update(self.about.as_bytes());
        for r in &self.rows { h.update(r.uri.as_bytes()); h.update(&r.id); h.update([r.public as u8]); }
        let mut v = self.n.to_be_bytes().to_vec(); v.extend(h.finalize()); v
    }
}
pub struct Lib { pub lists: HashMap<String, List>, pub root: List, pub sets: HashMap<String, Vec<(String, i64)>>, ids: u64, permission_n: u32, refresh: u32, access: u32 }
pub type Socket = Arc<Mutex<TcpStream>>;

fn hang(c: &mut TcpStream) -> std::io::Result<()> { c.shutdown(std::net::Shutdown::Both) }
pub fn b62(b: &[u8]) -> String { SpotifyId::from_raw(b).unwrap().to_base62() }
pub fn song(n: u8) -> String { format!("spotify:track:{}", b62(&gid(n))) }
/// Song number `n` of the ten thousand.
pub fn many(n: u32) -> String { let mut g = vec![0x33u8; 12]; g.extend(n.to_be_bytes()); format!("spotify:track:{}", b62(&g)) }
pub fn mine() -> String { b62(&gid(60)) }
pub fn big() -> String { b62(&gid(61)) }

impl Lib {
    pub fn new() -> Lib {
        let mut l = Lib { lists: HashMap::new(), root: List { name: "root".into(), owner: "fakeuser".into(), ..Default::default() }, sets: HashMap::new(), ids: 0, permission_n: 0, refresh: 0, access: 0 };
        let mk = |l: &mut Lib, name: &str, owner: &str, uris: Vec<String>| { let mut x = List { n: 1, name: name.into(), about: "About".into(), owner: owner.into(), public: false, rows: vec![] }; for (i, u) in uris.into_iter().enumerate() { let id = l.mark(); x.rows.push(Row { uri: u, id, ts: 1_700_000_000_000 + i as i64, by: "me".into(), public: false }) } x };
        let a = mk(&mut l, "A List", "spotify", vec![song(1), song(3), song(1), "spotify:local:A:B:C:100".into(), song(99)]);
        l.lists.insert("37i9dQZF1DXbIbVYph0Zr5".into(), a);
        let a = mk(&mut l, "Release Radar", "spotify", vec![song(1)]); l.lists.insert("37i9dQZF1DXbIbVYph0Zr6".into(), a);
        let a = mk(&mut l, "Mine", "fakeuser", vec![song(1), song(6), song(1), "spotify:local:Some+One:The+Album:A+Song:200".into(), song(8), song(1), song(9)]); l.lists.insert(mine(), a);
        let a = mk(&mut l, "Big", "fakeuser", (0..10_000).map(many).collect()); l.lists.insert(big(), a);
        let r = vec!["spotify:playlist:37i9dQZF1DXbIbVYph0Zr5".to_string(), "spotify:start-group:abc:My%20Folder".into(), "spotify:playlist:37i9dQZF1DXbIbVYph0Zr6".into(), "spotify:end-group:abc".into(), format!("spotify:playlist:{}", mine()), format!("spotify:playlist:{}", big())];
        let mut r = r;
        // FAKE_MANY: seventy more playlists.
        if flag("FAKE_MANY") > 0 { for k in 0..70u32 {
            let id = b62(&{ let mut g = vec![0x44u8; 12]; g.extend(k.to_be_bytes()); g });
            let a = mk(&mut l, &format!("List {k}"), if k % 2 == 0 { "fakeuser" } else { "spotify" }, (k * 130..k * 130 + 130).map(many).collect());
            l.lists.insert(id.clone(), a); r.push(format!("spotify:playlist:{id}"));
        } }
        for u in r { let id = l.mark(); l.root.rows.push(Row { uri: u, id, ts: 1, by: String::new(), public: false }) }
        l.root.n = 1;
        l.sets.insert("collection".into(), vec![(song(1), 1700000001), (format!("spotify:album:{}", b62(&gid(100))), 1700000003), (song(9), 1700000002), (song(8), 1700000008)]);
        l.sets.insert("artist".into(), vec![(format!("spotify:artist:{}", b62(&gid(110))), 1700000001)]);
        l.sets.insert("pins".into(), vec![(format!("spotify:album:{}", b62(&gid(100))), 1700000009), ("spotify:collection:tracks".into(), 1700000004)]);
        l.sets.insert("show".into(), vec![(format!("spotify:show:{}", b62(&gid(120))), 1700000001)]);
        l.sets.insert("listenlater".into(), vec![(format!("spotify:episode:{}", b62(&gid(121))), 1700000001)]);
        l
    }
    fn mark(&mut self) -> Vec<u8> { self.ids += 1; if flag("FAKE_NO_MARKS") > 0 { vec![] } else { (0xa000000000000000u64 + self.ids).to_be_bytes().to_vec() } }
    fn list(&mut self, id: Option<&str>) -> Option<&mut List> { match id { None => Some(&mut self.root), Some(i) => self.lists.get_mut(i) } }
}

fn attrs(l: &List) -> ListAttributes { let mut a = ListAttributes::new(); a.set_name(l.name.clone()); if !l.about.is_empty() { a.set_description(l.about.clone()); } if l.name != "Big" { a.set_picture(fid(7)); } a }

fn select(l: &List, from: usize, len: usize) -> SelectedListContent {
    let mut m = SelectedListContent::new(); m.set_revision(l.revision()); m.set_length(l.rows.len() as i32); m.attributes = MessageField::some(attrs(l)); m.set_owner_username(l.owner.clone());
    if l.owner == "fakeuser" { let c = m.capabilities.mut_or_insert_default(); c.set_can_view(true); c.set_can_edit_metadata(true); c.set_can_edit_items(true); }
    let c = m.contents.mut_or_insert_default(); c.set_pos(from as i32); c.set_truncated(from + len < l.rows.len());
    for r in l.rows.iter().skip(from).take(len) {
        let mut it = Item::new(); it.set_uri(r.uri.clone()); let a = it.attributes.mut_or_insert_default();
        if !r.by.is_empty() { a.set_added_by(r.by.clone()); } a.set_timestamp(r.ts); if !r.id.is_empty() { a.set_item_id(r.id.clone()); } if r.public { a.set_public(true) }
        c.items.push(it);
    }
    m
}

/// The id in the mark that opens a folder.
fn group(u: &str) -> Option<&str> { u.strip_prefix("spotify:start-group:").map(|x| x.split(':').next().unwrap()) }
enum Edit { Done, Conflict, Bad(String) }
/// playlist4's operations, one after another on the list as the ones before left it.
fn apply(lib: &mut Lib, id: Option<&str>, base: Option<&[u8]>, ops: &[Op]) -> Edit {
    let mut marks: Vec<Vec<u8>> = (0..5000).map(|_| vec![]).collect();
    let need: usize = ops.iter().map(|o| o.add.items.len()).sum(); marks.truncate(0); for _ in 0..need { let m = lib.mark(); marks.push(m) } marks.reverse();
    let Some(l) = lib.list(id) else { return Edit::Bad("no list".into()) };
    if let Some(b) = base { if b != l.revision() { return Edit::Conflict } }
    let mut rows = l.rows.clone(); let (mut name, mut about) = (l.name.clone(), l.about.clone());
    for o in ops {
        let indexed = || if base.is_none() { Some(Edit::Bad("an index without a base revision".into())) } else { None };
        let find = |rows: &Vec<Row>, i: &Item| rows.iter().position(|r| r.uri == i.uri() && (i.attributes.item_id().is_empty() || r.id == i.attributes.item_id()));
        match o.kind.unwrap().enum_value().unwrap() {
            op::Kind::ADD => {
                let a = &o.add;
                let before = a.add_before_item.as_ref().and_then(|b| rows.iter().position(|r| group(&r.uri).is_some() && group(&r.uri) == group(b.uri())));
                let at = if let Some(b) = before { b } else if a.add_last() { rows.len() } else if a.add_first() { 0 } else if let Some(i) = a.from_index { if let Some(b) = indexed() { return b } i as usize } else { return Edit::Bad("add where?".into()) };
                if at > rows.len() { return Edit::Bad("add beyond the end".into()) }
                for (k, i) in a.items.iter().enumerate() { rows.insert(at + k, Row { uri: i.uri().into(), id: marks.pop().unwrap(), ts: i.attributes.timestamp(), by: i.attributes.added_by().into(), public: i.attributes.public() }) }
            }
            op::Kind::REM => {
                let r = &o.rem; if r.items_as_key() { for i in &r.items { let Some(at) = rows.iter().position(|x| group(&x.uri).is_some() && group(&x.uri) == group(i.uri())) else { return Edit::Bad("by key would take every copy".into()) }; rows.remove(at); } continue }
                if let Some(b) = indexed() { return b }
                for k in 0..r.length() as usize { let at = r.from_index() as usize; if at >= rows.len() || r.items.get(k).map(|i| i.uri() != rows[at].uri).unwrap_or(false) { return Edit::Bad(format!("row {at} holds something else")) } rows.remove(at); }
            }
            op::Kind::MOV => {
                let m = &o.mov; let mut taken = vec![];
                if m.items.is_empty() {
                    if let Some(b) = indexed() { return b }
                    let (f, n, to) = (m.from_index() as usize, m.length() as usize, m.to_index() as usize); if f + n > rows.len() || to > rows.len() || (to > f && to < f + n) { return Edit::Bad("a move to nowhere".into()) }
                    let t: Vec<Row> = rows.drain(f..f + n).collect(); let at = if to > f { to - n } else { to }; for (k, r) in t.into_iter().enumerate() { rows.insert(at + k, r) } continue
                }
                for i in &m.items { let Some(at) = find(&rows, i) else { return Edit::Bad("the moved row is gone".into()) }; taken.push(rows.remove(at)); }
                let at = if m.add_last() { rows.len() } else if m.add_first() { 0 } else { match find(&rows, &m.add_before_item) { Some(x) => x, None => return Edit::Bad("no anchor".into()) } };
                for (k, r) in taken.into_iter().enumerate() { rows.insert(at + k, r) }
            }
            op::Kind::UPDATE_LIST_ATTRIBUTES => {
                let n = &o.update_list_attributes.new_attributes;
                if n.values.has_name() { name = n.values.name().into() } if n.values.has_description() { about = n.values.description().into() }
                for x in &n.no_value { if x.enum_value() == Ok(ListAttributeKind::LIST_DESCRIPTION) { about.clear() } }
            }
            op::Kind::UPDATE_ITEM_ATTRIBUTES => { if let Some(b) = indexed() { return b } let u = &o.update_item_attributes; let i = u.index() as usize; rows[i].public = u.new_attributes.values.public(); }
            _ => return Edit::Bad("an operation nobody knows".into()),
        }
    }
    l.rows = rows; l.name = name; l.about = about; l.n += 1; Edit::Done
}

impl World {
    /// Something another device does.
    fn someone_else(&self, id: Option<&str>) {
        let mut lib = self.lib.lock().unwrap(); let m = lib.mark();
        if let Some(l) = lib.list(id) { l.rows.insert(0, Row { uri: if id.is_none() { "spotify:playlist:37i9dQZF1DXbIbVYph0Zr9".into() } else { song(5) }, id: m, ts: 5, by: "other".into(), public: false }); l.n += 1; self.say("  someone else put a row on top".into()); }
    }
    fn push(&self, uri: &str, payloads: Value) {
        let text = json!({"type": "message", "method": "PATCH", "headers": {}, "uri": uri, "payloads": payloads}).to_string();
        self.sockets.lock().unwrap().retain(|s| frame(&mut s.lock().unwrap(), 1, text.as_bytes()).is_ok());
    }
    fn tell_list(&self, id: Option<&str>) {
        let rev = { let mut lib = self.lib.lock().unwrap(); lib.list(id).map(|l| l.revision()).unwrap_or_default() };
        match id {
            Some(i) => { let mut m = PlaylistModificationInfo::new(); m.set_uri(format!("spotify:playlist:{i}").into_bytes()); m.set_new_revision(rev); self.push(&format!("hm://playlist/v2/playlist/{i}"), json!([STANDARD.encode(m.write_to_bytes().unwrap())])) }
            None => { let mut m = RootlistModificationInfo::new(); m.set_new_revision(rev); self.push("hm://playlist/v2/user/fakeuser/rootlist", json!([STANDARD.encode(m.write_to_bytes().unwrap())])) }
        }
    }
    fn tell_set(&self, set: &str, uri: &str, removed: bool) {
        let b: Vec<&str> = uri.split(':').collect();
        self.push(&format!("hm://collection/{set}/fakeuser/json"), json!([json!({"items": [{"type": b[1], "identifier": b[2], "removed": removed, "addedAt": 1}]}).to_string()]));
    }
}

/// The trouble asked for with the change number `k`: what to do instead of an answer.
fn trouble(w: &World, id: Option<&str>) -> (bool, bool, bool) {
    let k = w.nth("change") + 1;
    if flag("FAKE_OTHER_EDIT") == k { w.someone_else(id) }
    (flag("FAKE_LOST_BEFORE") == k, flag("FAKE_LOST_ANSWER") == k, flag("FAKE_SLOW_DOWN") == k)
}

pub fn lists(w: &World, c: &mut TcpStream, method: &str, path: &str, query: &str, line: String, body: &[u8]) -> std::io::Result<()> {
    let f = form(query);
    if flag("FAKE_LISTS_DOWN") > 0 { w.say(format!("{line} -> 405")); return reply(c, 405, "", b"") }
    if path == "playlist/v2/playlist" && method == "POST" {
        // A Delta is taken too, but its operations are in a field that nobody reads here: a list without a name.
        let d = OpList::parse_from_bytes(body).unwrap(); w.say(format!("{line} canonical={} {}", d.write_to_bytes().unwrap() == body, blur(&d.to_string())));
        let (before, after, _) = trouble(w, None); if before { return hang(c) }
        let mut lib = w.lib.lock().unwrap(); let n = 200 + lib.lists.len() as u8; let id = b62(&gid(n));
        lib.lists.insert(id.clone(), List { n: 0, owner: "fakeuser".into(), public: f.get("base-permission").map(|s| s.as_str()) != Some("BLOCKED") || flag("FAKE_OPEN_NEW") > 0, ..Default::default() });
        let ops = if flag("FAKE_NAMELESS_NEW") > 0 { vec![] } else { d.ops.clone() };
        if let Edit::Bad(e) = apply(&mut lib, Some(&id), None, &ops) { w.say(format!("  BAD {e}")); return reply(c, 400, "", b"") }
        if after { return hang(c) }
        let mut r = CreateListReply::new(); r.set_uri(format!("spotify:playlist:{id}")); r.set_revision(lib.lists[&id].revision());
        return reply(c, 200, "", &r.write_to_bytes().unwrap());
    }
    let parts: Vec<&str> = path.split('/').collect();
    let id = if parts[2] == "user" { assert_eq!(parts[3], "fakeuser"); None } else { Some(parts[3].to_string()) };
    let id = id.as_deref();
    if parts.last() == Some(&"changes") {
        let m = ListChanges::parse_from_bytes(body).unwrap();
        let shown = m.to_string(); w.say(format!("{line} canonical={} {}", m.write_to_bytes().unwrap() == body, blur(&if shown.len() > 1500 { format!("{}.. ({} bytes)", shown.chars().take(300).collect::<String>(), shown.len()) } else { shown })));
        let (before, after, slow) = trouble(w, id);
        if slow { w.say("  -> 429".into()); return reply(c, 429, "Retry-After: 1\r\n", b"") }
        if before { w.say("  the line broke before".into()); return hang(c) }
        let done = { let mut lib = w.lib.lock().unwrap();
            match lib.list(id) { None => return reply(c, 404, "", b""), Some(l) if l.owner != "fakeuser" => { w.say("  not theirs".into()); return reply(c, 403, "", b"") } _ => {} }
            let ops: Vec<Op> = m.deltas.iter().flat_map(|d| d.ops.clone()).collect();
            apply(&mut lib, id, m.has_base_revision().then(|| m.base_revision()), &ops) };
        match done {
            Edit::Conflict => { w.say("  -> 409".into()); return reply(c, 409, "", b"") }
            Edit::Bad(e) => { w.say(format!("  BAD {e}")); return reply(c, 400, "", b"") }
            Edit::Done => {}
        }
        w.tell_list(id);
        if after { w.say("  done, but the answer is lost".into()); return hang(c) }
        let mut lib = w.lib.lock().unwrap(); let l = lib.list(id).unwrap(); let mut m = SelectedListContent::new(); m.set_revision(l.revision()); m.set_length(l.rows.len() as i32);
        return reply(c, 200, "", &m.write_to_bytes().unwrap());
    }
    w.say(line);
    let from: usize = f.get("from").and_then(|v| v.parse().ok()).unwrap_or(0); let len: usize = f.get("length").and_then(|v| v.parse().ok()).unwrap_or(100_000);
    let mut lib = w.lib.lock().unwrap();
    let heads: HashMap<String, List> = if id.is_none() { lib.lists.iter().map(|(k, v)| (k.clone(), List { rows: vec![Row::default(); v.rows.len()], ..v.clone() })).collect() } else { HashMap::new() };
    let Some(l) = lib.list(id) else { return reply(c, 404, "", b"") };
    let mut m = select(l, from, len);
    if id.is_none() {
        let rows: Vec<Row> = l.rows.iter().skip(from).take(len).cloned().collect();
        for r in rows {
            let mut me = MetaItem::new();
            if let Some(x) = r.uri.strip_prefix("spotify:playlist:") { match heads.get(x) { Some(h) => { me.attributes = MessageField::some(attrs(h)); me.set_length(h.rows.len() as i32); me.set_owner_username(h.owner.clone()); me.set_revision(h.revision()); if h.owner == "fakeuser" { me.capabilities.mut_or_insert_default().set_can_edit_items(true) } } None => me.set_status_code(404) } }
            m.contents.as_mut().unwrap().meta_items.push(me);
        }
    }
    drop(lib);
    reply(c, 200, "", &m.write_to_bytes().unwrap())
}

/// Times differ from run to run.
fn blur(s: &str) -> String { let mut out = String::new(); let mut n = 0; for ch in s.chars() { if ch.is_ascii_digit() { n += 1; out.push(ch); if n == 13 { let l = out.len(); out.truncate(l - 13); out.push('T'); } } else { n = 0; out.push(ch) } } out }

pub fn permission(w: &World, c: &mut TcpStream, method: &str, path: &str, line: String, body: &[u8]) -> std::io::Result<()> {
    let id = path.split('/').nth(3).unwrap().to_string(); let mut lib = w.lib.lock().unwrap(); let n = lib.permission_n;
    w.say(format!("{line} {}", String::from_utf8_lossy(body)));
    let Some(l) = lib.lists.get_mut(&id) else { return reply(c, 404, "", b"") };
    if method == "POST" { let v: Value = serde_json::from_slice(body).unwrap(); if v["revision"] != json!(STANDARD.encode(n.to_be_bytes())) { return reply(c, 409, "", b"") } l.public = v["permissionLevel"] == "VIEWER"; lib.permission_n += 1; return reply(c, 200, "", b"{}") }
    let level = if l.public { "VIEWER" } else { "BLOCKED" };
    reply(c, 200, "", json!({"revision": STANDARD.encode(n.to_be_bytes()), "permissionLevel": level}).to_string().as_bytes())
}

pub fn sets(w: &World, c: &mut TcpStream, path: &str, line: String, body: &[u8]) -> std::io::Result<()> {
    use p::collection2v2::*;
    if path.ends_with("paging") {
        let m = PageRequest::parse_from_bytes(body).unwrap(); w.say(format!("{line} canonical={} {m}", m.write_to_bytes().unwrap() == body));
        let lib = w.lib.lock().unwrap(); let Some(set) = lib.sets.get(&m.set) else { return reply(c, 403, "", b"") };
        // Pages of three, however many are asked for.
        let from: usize = m.pagination_token.strip_prefix("at").and_then(|x| x.parse().ok()).unwrap_or(0); let mut out = PageResponse::new();
        for (u, t) in set.iter().skip(from).take(3) { let mut i = CollectionItem::new(); i.uri = u.clone(); i.added_at = *t; out.items.push(i) }
        if from == 0 { let mut i = CollectionItem::new(); i.uri = song(77); i.is_removed = true; out.items.push(i) }
        if from + 3 < set.len() { out.next_page_token = format!("at{}", from + 3) }
        return reply(c, 200, "", &out.write_to_bytes().unwrap());
    }
    // ContainsRequest has the shape of WriteRequest.
    let m = WriteRequest::parse_from_bytes(body).unwrap(); w.say(format!("{line} canonical={} {}", m.write_to_bytes().unwrap() == body, blur10(&m.to_string())));
    let mut lib = w.lib.lock().unwrap(); let Some(set) = lib.sets.get_mut(&m.set) else { return reply(c, 403, "", b"") };
    if path.ends_with("contains") {
        let yes: Vec<u8> = m.items.iter().map(|i| set.iter().any(|x| x.0 == i.uri) as u8).collect();
        let mut out = vec![]; if flag("FAKE_UNPACKED") > 0 { for y in yes { out.extend([8, y]) } } else { out.extend([10, yes.len() as u8]); out.extend(yes) }
        return reply(c, 200, "", &out);
    }
    for i in &m.items { set.retain(|x| x.0 != i.uri); if !i.is_removed { set.insert(0, (i.uri.clone(), i.added_at)) } }
    drop(lib); for i in &m.items { w.tell_set(&m.set, &i.uri, i.is_removed) }
    let k = w.nth("write") + 1; if flag("FAKE_LOST_LIKE") == k { w.say("  done, but the answer is lost".into()); return hang(c) }
    reply(c, 200, "", b"")
}
fn blur10(s: &str) -> String { let mut out = String::new(); let mut n = 0; for ch in s.chars() { if ch.is_ascii_digit() { n += 1; out.push(ch); if n == 10 { let l = out.len(); let d = out[l - 10..].to_string(); if !d.starts_with("17000") { out.truncate(l - 10); out.push('T') } } } else { n = 0; out.push(ch) } } out }

// ---- the Web API

fn iso(ms: i64) -> String { let s = ms / 1000; let (d, t) = (s.div_euclid(86400), s.rem_euclid(86400)); let z = d + 719468; let era = z.div_euclid(146097); let doe = z.rem_euclid(146097); let yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365; let doy = doe - (365 * yoe + yoe / 4 - yoe / 100); let mp = (5 * doy + 2) / 153; let (y, m) = (yoe + era * 400 + (mp >= 10) as i64, if mp < 10 { mp + 3 } else { mp - 9 }); format!("{y:04}-{m:02}-{:02}T{:02}:{:02}:{:02}Z", doy - (153 * mp + 2) / 5 + 1, t / 3600, t / 60 % 60, t % 60) }
fn thing(uri: &str) -> Value { let id = uri.rsplit(':').next().unwrap(); json!({"uri": uri, "id": id, "name": format!("Thing {}", &id[18..]), "duration_ms": 61000, "artists": [{"name": "First Artist", "uri": format!("spotify:artist:{}", b62(&gid(110)))}], "album": {"name": "The Album", "uri": format!("spotify:album:{}", b62(&gid(100))), "images": []}, "images": [{"url": "https://i.scdn.co/image/aa", "width": 300, "height": 300}], "release_date": "2013-05-17", "album_type": "album", "publisher": "A Publisher"}) }
fn snap(l: &List) -> String { STANDARD_NO_PAD.encode(l.revision()) }
fn web_list(id: &str, l: &List) -> Value { json!({"id": id, "uri": format!("spotify:playlist:{id}"), "name": l.name, "description": l.about, "owner": {"id": l.owner, "display_name": l.owner}, "public": l.public, "collaborative": false, "snapshot_id": snap(l), "images": [{"url": "https://i.scdn.co/image/bb", "width": null, "height": null}], "items": {"total": l.rows.len()}}) }
fn page(items: Vec<Value>, q: &HashMap<String, String>) -> Value { let from: usize = q.get("offset").and_then(|x| x.parse().ok()).unwrap_or(0); let n: usize = q.get("limit").and_then(|x| x.parse().ok()).unwrap_or(20); assert!(n <= 50); json!({"total": items.len(), "offset": from, "limit": n, "items": items.into_iter().skip(from).take(n).collect::<Vec<Value>>()}) }

pub fn token(w: &World, c: &mut TcpStream, f: &HashMap<String, String>, code_ok: bool) -> std::io::Result<()> {
    let mut lib = w.lib.lock().unwrap(); let ok = f["client_id"] == "a".repeat(32) && if f["grant_type"] == "refresh_token" { f["refresh_token"] == format!("app-refresh-{}", lib.refresh) } else { code_ok };
    w.say(format!("HTTP app token {} right={ok}", f["grant_type"]));
    if !ok || flag("FAKE_APP_REVOKED") > 0 { return reply(c, 400, "", b"{\"error\":\"invalid_grant\"}") }
    lib.refresh += 1; lib.access += 1;
    reply(c, 200, "", json!({"access_token": format!("app-access-{}", lib.access), "token_type": "Bearer", "expires_in": 3600, "refresh_token": format!("app-refresh-{}", lib.refresh), "scope": "x"}).to_string().as_bytes())
}

pub fn web(w: &World, c: &mut TcpStream, method: &str, path: &str, query: &str, h: &HashMap<String, String>, body: &[u8]) -> std::io::Result<()> {
    let q = form(query); let v: Value = if body.is_empty() { Value::Null } else { serde_json::from_slice(body).unwrap() };
    w.say(format!("WEB {method} {path}?{query} {}", blur(&v.to_string())));
    let auth = h.get("authorization").cloned().unwrap_or_default(); let right = { format!("Bearer app-access-{}", w.lib.lock().unwrap().access) };
    if auth != right { w.say("  -> 401".into()); return reply(c, 401, "", b"") }
    let k = w.nth("web") + 1; if flag("FAKE_WEB_SLOW") == k { w.say("  -> 429".into()); return reply(c, 429, "Retry-After: 1\r\n", b"") }
    if flag("FAKE_WEB_QUOTA") > 0 && path != "v1/me" { return reply(c, 429, "Retry-After: 3600\r\n", b"") }
    let send = |c: &mut TcpStream, v: Value| reply(c, 200, "Content-Type: application/json\r\n", v.to_string().as_bytes());
    let parts: Vec<&str> = path.split('/').skip(1).collect();
    match (method, &parts[..]) {
        ("GET", ["me"]) => send(c, json!({"id": if flag("FAKE_OTHER_ACCOUNT") > 0 { "someone-else" } else { "fakeuser" }})),
        ("GET", ["me", "playlists"]) => { let lib = w.lib.lock().unwrap(); let items = lib.root.rows.iter().filter_map(|r| r.uri.strip_prefix("spotify:playlist:")).filter_map(|i| lib.lists.get(i).filter(|l| l.owner == "fakeuser").map(|l| web_list(i, l))).collect(); send(c, page(items, &q)) }
        ("POST", ["me", "playlists"]) => {
            let (before, after, _) = trouble(w, None); if before { return hang(c) }
            let mut lib = w.lib.lock().unwrap(); let id = b62(&gid(200 + lib.lists.len() as u8)); let m = lib.mark();
            lib.lists.insert(id.clone(), List { n: 1, name: v["name"].as_str().unwrap().into(), about: v["description"].as_str().unwrap().into(), owner: "fakeuser".into(), public: v["public"].as_bool().unwrap(), rows: vec![] });
            lib.root.rows.insert(0, Row { uri: format!("spotify:playlist:{id}"), id: m, ts: now() * 1000, ..Default::default() }); lib.root.n += 1;
            if after { return hang(c) } let r = web_list(&id, &lib.lists[&id]); send(c, r)
        }
        ("GET", ["me", kind]) if ["tracks", "albums", "shows", "episodes"].contains(kind) => { let one = &kind[..kind.len() - 1]; let lib = w.lib.lock().unwrap(); let set = match *kind { "tracks" | "albums" => "collection", "shows" => "show", _ => "listenlater" }; let items = lib.sets[set].iter().filter(|x| x.0.starts_with(&format!("spotify:{one}:"))).map(|x| json!({"added_at": iso(x.1 * 1000), one: thing(&x.0)})).collect(); send(c, page(items, &q)) }
        ("GET", ["me", "following"]) => { let lib = w.lib.lock().unwrap(); let items: Vec<Value> = lib.sets["artist"].iter().map(|x| thing(&x.0)).collect(); send(c, json!({"artists": {"items": items, "cursors": {"after": null}}})) }
        ("GET", ["me", "player", "recently-played"]) => send(c, json!({"items": [{"track": thing(&song(1)), "played_at": "2026-12-26T10:00:00.123Z"}]})),
        (_, ["me", "library", ..]) => {
            let uris: Vec<String> = q["uris"].split(',').map(|s| s.to_string()).collect(); assert!(uris.len() <= 40);
            let set = |u: &str| match u.split(':').nth(1).unwrap() { "artist" => "artist", "show" => "show", "episode" => "listenlater", _ => "collection" };
            let mut lib = w.lib.lock().unwrap();
            if parts.len() == 3 { let r: Vec<bool> = uris.iter().map(|u| if u.contains(":playlist:") { lib.root.rows.iter().any(|r| r.uri == *u) } else { lib.sets[set(u)].iter().any(|x| x.0 == *u) }).collect(); return send(c, json!(r)) }
            for u in &uris { if u.contains(":playlist:") { lib.root.rows.retain(|r| r.uri != *u); if method == "PUT" { let m = lib.mark(); lib.root.rows.insert(0, Row { uri: u.clone(), id: m, ts: 9, ..Default::default() }) } lib.root.n += 1; } else { let s = lib.sets.get_mut(set(u)).unwrap(); s.retain(|x| x.0 != *u); if method == "PUT" { s.insert(0, (u.clone(), now())) } } }
            reply(c, 200, "", b"")
        }
        (_, ["playlists", id, rest @ ..]) => {
            let mut lib = w.lib.lock().unwrap(); let m: Vec<Vec<u8>> = (0..100).map(|_| lib.mark()).collect();
            let Some(l) = lib.lists.get_mut(*id) else { return reply(c, 404, "", b"") };
            // A new app sees only its person's own lists.
            if l.owner != "fakeuser" { return reply(c, 404, "", b"") }
            if method == "GET" { return if rest.is_empty() { send(c, web_list(id, l)) } else { let items = l.rows.iter().map(|r| json!({"added_at": iso(r.ts), "added_by": {"id": r.by}, "is_local": r.uri.contains(":local:"), "item": {"uri": r.uri}})).collect(); send(c, page(items, &q)) } }
            if rest.is_empty() { if let Some(x) = v["name"].as_str() { l.name = x.into() } if let Some(x) = v["description"].as_str() { l.about = x.into() } if let Some(x) = v["public"].as_bool() { l.public = x } l.n += 1; return reply(c, 200, "", b"") }
            drop(lib); let (before, after, _) = trouble(w, Some(*id)); if before { return hang(c) }
            let mut lib = w.lib.lock().unwrap(); let l = lib.lists.get_mut(*id).unwrap();
            if method != "POST" && v["snapshot_id"] != json!(snap(l)) { w.say("  -> 409 (it says so for a stale snapshot)".into()); return reply(c, 409, "", b"") }
            match method {
                "POST" => { let at = v["position"].as_u64().unwrap() as usize; for (i, u) in v["uris"].as_array().unwrap().iter().enumerate() { assert!(!u.as_str().unwrap().contains(":local:")); l.rows.insert(at + i, Row { uri: u.as_str().unwrap().into(), id: m[i].clone(), ts: now() * 1000, by: "fakeuser".into(), public: false }) } }
                "DELETE" => for x in v["items"].as_array().unwrap() { l.rows.retain(|r| r.uri != x["uri"].as_str().unwrap()) },
                _ => { let (s, b, n) = (v["range_start"].as_u64().unwrap() as usize, v["insert_before"].as_u64().unwrap() as usize, v["range_length"].as_u64().unwrap() as usize); let t: Vec<Row> = l.rows.drain(s..s + n).collect(); let at = if b > s { b - n } else { b }; for (i, r) in t.into_iter().enumerate() { l.rows.insert(at + i, r) } }
            }
            l.n += 1; let sn = snap(l); drop(lib); w.tell_list(Some(*id)); if after { w.say("  done, but the answer is lost".into()); return hang(c) }
            send(c, json!({"snapshot_id": sn}))
        }
        ("GET", ["search"]) => { let n: usize = q["limit"].parse().unwrap(); assert!(n <= 10); let k = |kind: &str, n: u8| json!({"total": 300, "items": [thing(&format!("spotify:{kind}:{}", b62(&gid(n)))), null]}); send(c, json!({"tracks": k("track", 8), "albums": k("album", 100), "artists": k("artist", 110), "playlists": k("playlist", 60), "shows": k("show", 120), "episodes": k("episode", 121)})) }
        _ => reply(c, 404, "", b""),
    }
}

// ---- named queries

pub fn query(w: &World, c: &mut TcpStream, h: &HashMap<String, String>, line: String, body: &[u8]) -> std::io::Result<()> {
    let v: Value = serde_json::from_slice(body).unwrap(); w.say(format!("{line} {} {}", v["operationName"], v["variables"]));
    if !h.get("authorization").map(|a| a.starts_with("Bearer login5-")).unwrap_or(false) { return reply(c, 401, "", b"") }
    let k = w.nth("query") + 1; if flag("FAKE_QUERY_SLOW") == k { return reply(c, 429, "Retry-After: 1\r\n", b"") }
    if flag("FAKE_NO_QUERIES") > 0 || (flag("FAKE_OLD_QUERY") > 0 && k == 1) { return reply(c, if k % 2 == 0 { 412 } else { 200 }, "", b"{\"errors\":[{\"message\":\"PersistedQueryNotFound\"}]}") }
    let pics = json!({"sources": [{"url": "https://i.scdn.co/image/cc", "width": 640, "height": 640}, {"url": "https://i.scdn.co/image/dd", "width": 64, "height": 64}]});
    let u = |k: &str, n: u8| format!("spotify:{k}:{}", b62(&gid(n)));
    let list = |id: &str, name: &str| json!({"content": {"data": {"__typename": "Playlist", "uri": format!("spotify:playlist:{id}"), "name": name, "description": "For you", "images": {"items": [pics]}, "ownerV2": {"data": {"name": "Spotify", "uri": "spotify:user:spotify"}}}}});
    let songs: Vec<Value> = [20u8, 21, 22, 23, 24, 8].iter().map(|n| json!({"item": {"data": {"uri": u("track", *n), "name": format!("Found {n} {}", v["variables"]["searchTerm"].as_str().unwrap_or("")), "duration": {"totalMilliseconds": 61008}, "contentRating": {"label": "EXPLICIT"}, "albumOfTrack": {"name": "The Album", "uri": u("album", 100), "coverArt": pics}, "artists": {"items": [{"uri": u("artist", 110), "profile": {"name": "First Artist"}}]}, "playability": {"playable": true}}}})).collect();
    let r = match v["operationName"].as_str().unwrap() {
        "searchDesktop" => json!({"searchV2": {
            "tracksV2": {"totalCount": 1000, "items": songs},
            "albumsV2": {"totalCount": 1, "items": [{"data": {"uri": u("album", 100), "name": "The Album", "type": "ALBUM", "date": {"year": 2013}, "artists": {"items": [{"uri": u("artist", 110), "profile": {"name": "First Artist"}}]}, "coverArt": pics}}]},
            "artists": {"totalCount": 1, "items": [{"data": {"uri": u("artist", 110), "profile": {"name": "First Artist"}, "visuals": {"avatarImage": pics}}}]},
            "playlists": {"totalCount": 1, "items": [{"data": list("37i9dQZF1DXbIbVYph0Zr5", "A List")["content"]["data"]}]},
            "podcasts": {"totalCount": 1, "items": [{"data": {"uri": u("show", 120), "name": "The Show", "publisher": {"name": "A Publisher"}, "coverArt": pics}}]},
            "episodes": {"totalCount": 1, "items": [{"data": {"uri": u("episode", 121), "name": "An Episode", "duration": {"totalMilliseconds": 99000}, "podcastV2": {"data": {"name": "The Show"}}, "coverArt": pics}}]}}}),
        "libraryV3" => { let lib = w.lib.lock().unwrap(); let pins: Vec<String> = lib.sets["pins"].iter().map(|x| x.0.clone()).collect();
            let day = |ms: i64| if ms > 0 { json!({"isoString": iso(ms)}) } else { Value::Null }; let mut all: Vec<(String, i64)> = vec![("spotify:collection:tracks".into(), 1_600_000_000_000)];
            for r in &lib.root.rows { if let Some(g) = group(&r.uri) { all.push((format!("spotify:user:fakeuser:folder:{g}"), r.ts)) } else if r.uri.starts_with("spotify:playlist:") { all.push((r.uri.clone(), r.ts)) } }
            for k in ["collection", "artist", "show"] { for x in &lib.sets[k] { if !x.0.contains(":track:") { all.push((x.0.clone(), x.1 * 1000)) } } }
            let mut sorted: Vec<(String, i64, bool)> = pins.iter().map(|p| (p.clone(), all.iter().find(|x| x.0 == *p).map(|x| x.1).unwrap_or(0), true)).collect(); sorted.extend(all.into_iter().filter(|x| !pins.contains(&x.0)).map(|x| (x.0, x.1, false)));
            let (n, from) = (v["variables"]["limit"].as_u64().unwrap() as usize, v["variables"]["offset"].as_u64().unwrap() as usize); let total = sorted.len();
            json!({"me": {"libraryV3": {"__typename": "LibraryPage", "totalCount": total, "selectedSortOrder": {"id": "Recents", "name": "Recents"}, "items": sorted.into_iter().skip(from).take(n).map(|x| json!({"pinned": x.2, "addedAt": day(x.1), "playedAt": if x.0 == u("artist", 110) { day(1_700_000_500_000) } else { Value::Null }, "depth": 0, "item": {"__typename": "X", "_uri": x.0}})).collect::<Vec<Value>>()}}}) }
        "pinLibraryItem" | "unpinLibraryItem" => { let on = v["operationName"] == "pinLibraryItem"; let it = v["variables"]["pinnableItemUri"].as_str().unwrap().replace("spotify:user:fakeuser:collection", "spotify:collection:tracks"); let mut lib = w.lib.lock().unwrap(); let set = lib.sets.get_mut("pins").unwrap();
            if on && set.len() >= 4 - flag("FAKE_FULL_PINS") as usize * 2 { json!({"pinItemInLibrary": {"pinResult": "FAILED_ITEM_LIMIT_REACHED", "pinLimit": set.len()}}) } else { set.retain(|x| x.0 != it); if on { set.insert(0, (it, now())) } json!({"pinItemInLibrary": {"pinResult": "SUCCESSFUL", "pinLimit": 4}}) } }
        "homeSection" => json!({"homeSections": {"sections": [{"sectionItems": {"totalCount": 2, "items": [list("37i9dQZF1EYkqdzj48dyYq", "DJ"), list("37i9dQZF1DXbIbVYph0Zr6", "Discover Weekly")]}}]}}),
        "queryArtistRelated" => json!({"artistUnion": {"relatedContent": {"relatedArtists": {"items": [{"uri": u("artist", 111), "profile": {"name": "Second Artist"}, "visuals": {"avatarImage": pics}}]}}}}),
        "queryWhatsNewFeed" => json!({"whatsNewFeedItems": {"items": [{"content": {"data": {"__typename": "Album", "uri": u("album", 100), "name": "The Album", "date": {"isoString": "2026-12-01T00:00:00Z"}, "artists": {"items": [{"profile": {"name": "First Artist"}}]}, "coverArt": pics}}}]}}),
        _ => return reply(c, 404, "", b""),
    };
    reply(c, 200, "", json!({"data": r}).to_string().as_bytes())
}

/// Albums, artists and shows for extended metadata.
pub fn record(kind: i32, id: &[u8]) -> Option<Vec<u8>> {
    use p::metadata::*;
    if id[..15] != gid(0)[..15] { return None }
    let n = id[15]; let pic = |i: u8, z: i32| { let mut im = Image::new(); im.set_file_id(fid(i)); im.set_width(z); im };
    match kind {
        9 if (100..110).contains(&n) => { let mut a = Album::new(); a.set_gid(id.to_vec()); a.set_name(if n == 100 { "The Album".into() } else { format!("Album {n}") }); a.set_type(if n < 103 { album::Type::ALBUM } else { album::Type::SINGLE }); a.set_label("A Label".into()); let d = a.date.mut_or_insert_default(); d.set_year(2010 + n as i32 - 100); d.set_month(5); if n == 100 { d.set_day(7) } a.cover_group.mut_or_insert_default().image.push(pic(201, 300));
            for (i, x) in ["First Artist", "Second Artist"].iter().enumerate() { let mut r = Artist::new(); r.set_gid(gid(110 + i as u8)); r.set_name(x.to_string()); a.artist.push(r) }
            for d in [vec![1u8, 3], vec![9]] { let mut disc = Disc::new(); for t in d { let mut x = Track::new(); x.set_gid(gid(t)); disc.track.push(x) } a.disc.push(disc) }
            let mut cp = Copyright::new(); cp.set_text("2010 A Label".into()); a.copyright.push(cp); Some(a.write_to_bytes().unwrap()) }
        8 if (110..115).contains(&n) => { let mut a = Artist::new(); a.set_gid(id.to_vec()); a.set_name(["First Artist", "Second Artist", "Third", "Fourth", "Fifth"][n as usize - 110].into()); a.portrait_group.mut_or_insert_default().image.push(pic(202, 640));
            for (cc, ts) in [("ZZ", vec![6u8]), ("DE", vec![1, 9]), ("US", vec![8])] { let mut t = TopTracks::new(); t.set_country(cc.into()); for x in ts { let mut k = Track::new(); k.set_gid(gid(x)); t.track.push(k) } a.top_track.push(t) }
            let grp = |ids: &[u8]| { let mut g = AlbumGroup::new(); for i in ids { let mut x = Album::new(); x.set_gid(gid(*i)); g.album.push(x) } g };
            a.album_group.push(grp(&[100, 109])); a.album_group.push(grp(&[101])); a.single_group.push(grp(&[103])); a.compilation_group.push(grp(&[104])); a.appears_on_group.push(grp(&[105]));
            let mut b = Biography::new(); b.set_text("Some words.".into()); a.biography.push(b);
            if flag("FAKE_RELATED") > 0 { let mut r = Artist::new(); r.set_gid(gid(112)); a.related.push(r) } Some(a.write_to_bytes().unwrap()) }
        11 if n == 120 => { let mut s = Show::new(); s.set_gid(id.to_vec()); s.set_name("The Show".into()); s.set_description("About it".into()); s.set_publisher("A Publisher".into()); s.cover_image.mut_or_insert_default().image.push(pic(203, 300)); for i in [121u8, 122] { let mut e = Episode::new(); e.set_gid(gid(i)); s.episode.push(e) } Some(s.write_to_bytes().unwrap()) }
        _ => None,
    }
}

// ---- the dealer and connect state

fn frame(c: &mut TcpStream, op: u8, data: &[u8]) -> std::io::Result<()> {
    let mut b = vec![0x80 | op]; if data.len() < 126 { b.push(data.len() as u8) } else if data.len() < 65536 { b.push(126); b.extend((data.len() as u16).to_be_bytes()) } else { b.push(127); b.extend((data.len() as u64).to_be_bytes()) }
    b.extend(data); c.write_all(&b)
}
pub fn dealer(w: &World, c: &mut TcpStream, r: &mut BufReader<TcpStream>, h: &HashMap<String, String>, query: &str) -> std::io::Result<()> {
    let ok = form(query).get("access_token").map(|t| t.starts_with("login5-")).unwrap_or(false); w.say(format!("DEALER right={ok}"));
    if !ok || flag("FAKE_NO_DEALER") > 0 { return reply(c, 401, "", b"") }
    let key = STANDARD.encode(Sha1::digest(format!("{}258EAFA5-E914-47DA-95CA-C5AB0DC85B11", h["sec-websocket-key"])));
    write!(c, "HTTP/1.1 101 X\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: {key}\r\n\r\n")?;
    let s: Socket = Arc::new(Mutex::new(c.try_clone()?));
    frame(&mut s.lock().unwrap(), 1, json!({"type": "message", "method": "PUT", "headers": {"Content-Type": "text/plain", "Spotify-Connection-Id": "conn-1=="}, "uri": "hm://pusher/v1/connections/conn-1%3D%3D"}).to_string().as_bytes())?;
    w.sockets.lock().unwrap().push(s.clone());
    let life = flag("FAKE_DEALER_LIFE"); if life > 0 && w.nth("dealer") == 0 { let q = c.try_clone()?; std::thread::spawn(move || { std::thread::sleep(std::time::Duration::from_secs(life as u64)); let _ = q.shutdown(std::net::Shutdown::Both); }); }
    loop {
        let mut a = [0u8; 2]; r.read_exact(&mut a)?; let mut n = (a[1] & 127) as usize; if n == 126 { let mut b = [0u8; 2]; r.read_exact(&mut b)?; n = u16::from_be_bytes(b) as usize } else if n == 127 { let mut b = [0u8; 8]; r.read_exact(&mut b)?; n = u64::from_be_bytes(b) as usize }
        let mut m = [0u8; 4]; r.read_exact(&mut m)?; let mut d = vec![0u8; n]; r.read_exact(&mut d)?; for i in 0..n { d[i] ^= m[i % 4] }
        match a[0] & 15 { 9 => { if flag("FAKE_NO_PONG") == 0 { frame(&mut s.lock().unwrap(), 10, &d)? } } 1 => w.say(format!("DEALER heard {}", String::from_utf8_lossy(&d))), 8 => return Ok(()), _ => {} }
    }
}

pub fn connect(w: &World, c: &mut TcpStream, method: &str, path: &str, h: &HashMap<String, String>, line: String, body: &[u8]) -> std::io::Result<()> {
    use p::connect::*;
    if path.ends_with("/inactive") { w.say(format!("{line} connection={:?}", h.get("x-spotify-connection-id"))); return reply(c, 200, "", b""); }
    if path.starts_with("connect-state/v1/devices/") && method == "PUT" {
        let mut m = PutStateRequest::parse_from_bytes(body).unwrap(); let same = m.write_to_bytes().unwrap() == body;
        let state = m.device.player_state.clone(); let info = m.device.device_info.clone(); let shown = !info.capabilities.hidden; let active = m.is_active;
        m.client_side_timestamp = 0; m.started_playing_at = (m.started_playing_at > 0) as u64;
        let ps = m.device.as_mut().unwrap().player_state.as_mut().unwrap(); ps.timestamp = (ps.timestamp > 0) as i64; if !ps.playback_id.is_empty() { ps.playback_id = format!("{} long", ps.playback_id.len()) } ps.session_id = format!("{} long", ps.session_id.len());
        w.say(format!("{line} canonical={same} connection={:?} {m}", h.get("x-spotify-connection-id")));
        let mut cl = Cluster::new(); let mut phone = DeviceInfo::new(); phone.name = "A Phone".into(); phone.device_id = "phone-1".into(); phone.volume = 32768; phone.device_type = p::devices::DeviceType::SMARTPHONE.into();
        cl.device.insert("phone-1".into(), phone); let me = info.device_id.clone(); cl.device.insert(me.clone(), info.unwrap());
        if active { cl.active_device_id = me; cl.player_state = state } else { cl.active_device_id = "phone-1".into(); let ps = cl.player_state.mut_or_insert_default(); ps.is_playing = true; ps.context_uri = "spotify:playlist:37i9dQZF1DXbIbVYph0Zr5".into(); ps.duration = 61001; ps.position_as_of_timestamp = 1234; ps.track.mut_or_insert_default().uri = song(1); }
        reply(c, 200, "", &cl.write_to_bytes().unwrap())?;
        if flag("FAKE_PUSH") > 0 && w.nth("push") == 0 {
            let m = mine(); w.someone_else(Some(&m)); w.tell_list(Some(&m)); w.tell_list(None); w.tell_set("collection", &song(9), true); w.tell_set("artist", &format!("spotify:artist:{}", b62(&gid(111))), false);
            let mut v = SetVolumeCommand::new(); v.volume = 13107; w.push("hm://connect-state/v1/connect/volume", json!([STANDARD.encode(v.write_to_bytes().unwrap())]));
            let mut cu = ClusterUpdate::new(); let c = cu.cluster.mut_or_insert_default(); c.active_device_id = "tv-9".into(); let mut d = DeviceInfo::new(); d.name = "A TV".into(); d.device_id = "tv-9".into(); d.device_type = p::devices::DeviceType::TV.into(); c.device.insert("tv-9".into(), d); let ps = c.player_state.mut_or_insert_default(); ps.is_playing = true; ps.is_paused = true; ps.track.mut_or_insert_default().uri = song(8);
            let t = json!({"type": "message", "method": "PUT", "headers": {"Transfer-Encoding": "gzip"}, "uri": "hm://connect-state/v1/cluster", "payloads": [STANDARD.encode(gzip(&cu.write_to_bytes().unwrap()))]}).to_string();
            for s in w.sockets.lock().unwrap().iter() { let _ = frame(&mut s.lock().unwrap(), 1, t.as_bytes()); }
        }
        if shown && w.nth("command") == 0 {
            // A phone steers us; packed, as Spotify does.
            for cmd in [json!({"endpoint": "pause", "logging_params": {}}), json!({"endpoint": "seek_to", "value": 5000, "position": 5000}), json!({"endpoint": "play", "context": {"uri": "spotify:playlist:37i9dQZF1DXbIbVYph0Zr5"}, "options": {"skip_to": {"track_index": 2}, "seek_to": 7}}), json!({"endpoint": "transfer", "data": STANDARD.encode(transfer()), "options": {}, "from_device_identifier": "phone-1"}), json!({"endpoint": "dance"})] {
                let t = json!({"message_id": 77, "sent_by_device_id": "phone-1", "command": cmd}).to_string();
                let m = json!({"type": "request", "message_ident": "hm://connect-state/v1/player/command", "key": "k-1/a", "headers": {"Transfer-Encoding": "gzip"}, "payload": {"compressed": STANDARD.encode(gzip(t.as_bytes()))}}).to_string();
                for s in w.sockets.lock().unwrap().iter() { let _ = frame(&mut s.lock().unwrap(), 1, m.as_bytes()); }
            }
        }
        return Ok(());
    }
    if path.starts_with("connect-state/v1/player/command/from/") {
        // As librespot reads what comes to it. FAKE_BRIDGE: the file from which another pretended player takes it.
        let v: serde_json::Value = serde_json::from_slice(body).unwrap_or_default();
        match serde_json::from_value::<librespot_core::dealer::protocol::Command>(v["command"].clone()) {
            Ok(librespot_core::dealer::protocol::Command::Unknown(_)) => w.say("a command librespot doesn't know".into()),
            Err(e) => w.say(format!("a command librespot can't read: {e}")),
            Ok(_) => {}
        }
        if let Ok(f) = std::env::var("FAKE_BRIDGE") { let _ = std::fs::write(format!("{f}.new"), body); let _ = std::fs::rename(format!("{f}.new"), f); }
    }
    w.say(format!("{line} {}", String::from_utf8_lossy(body)));
    reply(c, 200, "", b"")
}

/// Gzip with stored blocks is gzip too.
fn gzip(d: &[u8]) -> Vec<u8> {
    let mut o = vec![0x1f, 0x8b, 8, 0, 0, 0, 0, 0, 0, 255, 1]; o.extend((d.len() as u16).to_le_bytes()); o.extend((!(d.len() as u16)).to_le_bytes()); o.extend(d);
    let mut c = !0u32; for b in d { c ^= *b as u32; for _ in 0..8 { c = if c & 1 == 1 { (c >> 1) ^ 0xedb88320 } else { c >> 1 } } } o.extend((!c).to_le_bytes()); o.extend((d.len() as u32).to_le_bytes()); o
}
#[allow(unused_imports)] use std::io::BufRead as _; const _: fn() = || { let _: Option<Box<dyn BufRead>> = None; };

fn transfer() -> Vec<u8> {
    let mut t = p::transfer_state::TransferState::new(); let pb = t.playback.mut_or_insert_default(); pb.set_position_as_of_timestamp(4321); pb.current_track.mut_or_insert_default().set_gid(gid(8));
    t.current_session.mut_or_insert_default().context.mut_or_insert_default().set_uri("spotify:album:0wcFtOGNXQnQFZ8QRh12VC".into()); t.write_to_bytes().unwrap()
}
/// The messages of changes, for the Blood tests.
pub fn vectors() {
    let item = |u: &str, by: &str, ts: i64, id: &[u8]| { let mut i = Item::new(); i.set_uri(u.into()); if !by.is_empty() { i.attributes.mut_or_insert_default().set_added_by(by.into()) } if ts > 0 { i.attributes.mut_or_insert_default().set_timestamp(ts) } if !id.is_empty() { i.attributes.mut_or_insert_default().set_item_id(id.to_vec()) } i };
    let changes = |base: &[u8], ops: Vec<Op>| { let mut d = Delta::new(); d.ops = ops; let mut i = ChangeInfo::new(); i.set_user("someone".into()); i.set_timestamp(1_700_000_000_000); d.info = MessageField::some(i); let mut c = ListChanges::new(); if !base.is_empty() { c.set_base_revision(base.to_vec()) } c.deltas.push(d); hex::encode(c.write_to_bytes().unwrap()) };
    let op = |k: op::Kind| { let mut o = Op::new(); o.set_kind(k); o };
    let rem = |i: i32, u: &str| { let mut o = op(op::Kind::REM); let r = o.rem.mut_or_insert_default(); r.set_from_index(i); r.set_length(1); r.items.push(item(u, "", 0, &[])); o };
    println!("chg_remove {}", changes(b"revision", vec![rem(4, "spotify:track:a"), rem(0, "spotify:track:a")]));
    let mut o = op(op::Kind::ADD); let a = o.add.mut_or_insert_default(); a.set_from_index(2); a.items.push(item("spotify:track:b", "someone", 1_700_000_000_001, &[])); a.items.push(item("spotify:track:c", "", 0, &[])); println!("chg_add {}", changes(b"revision", vec![o]));
    let mut o = op(op::Kind::ADD); let a = o.add.mut_or_insert_default(); a.set_add_first(true); a.items.push(item("spotify:track:b", "", 0, &[])); println!("chg_add_first {}", changes(b"", vec![o]));
    let mut o = op(op::Kind::ADD); let a = o.add.mut_or_insert_default(); a.set_add_last(true); a.items.push(item("spotify:track:b", "", 0, &[])); println!("chg_add_last {}", changes(b"", vec![o]));
    let mut o = op(op::Kind::MOV); let m = o.mov.mut_or_insert_default(); m.items.push(item("spotify:track:a", "", 0, &[1, 2])); m.add_before_item = MessageField::some(item("spotify:track:b", "", 0, &[3, 4])); println!("chg_move {}", changes(b"", vec![o]));
    let mut o = op(op::Kind::UPDATE_LIST_ATTRIBUTES); let n = o.update_list_attributes.mut_or_insert_default().new_attributes.mut_or_insert_default(); n.values.mut_or_insert_default().set_name("New".into()); n.no_value.push(ListAttributeKind::LIST_DESCRIPTION.into()); println!("chg_words {}", changes(b"", vec![o]));
    let mut o = op(op::Kind::UPDATE_ITEM_ATTRIBUTES); let u = o.update_item_attributes.mut_or_insert_default(); u.set_index(1); u.new_attributes.mut_or_insert_default().values.mut_or_insert_default().set_public(true); println!("chg_show {}", changes(b"revision", vec![o]));
    use p::collection2v2::*; let mut m = WriteRequest::new(); m.username = "someone".into(); m.set = "collection".into(); for (u, t, r) in [("spotify:track:a", 1_700_000_000, false), ("spotify:track:b", 0, true)] { let mut i = CollectionItem::new(); i.uri = u.into(); i.added_at = t; i.is_removed = r; m.items.push(i) }
    let mut on = m.clone(); on.items.truncate(1); let mut off = m; off.items.remove(0); println!("chg_like {}", hex::encode(on.write_to_bytes().unwrap())); println!("chg_unlike {}", hex::encode(off.write_to_bytes().unwrap()));
}
