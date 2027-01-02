//! A fake Spotify: access point (TCP) and every HTTPS host (plain HTTP on one port).
//! Written with librespot's own protocol, shannon and rsa crates, so it is not our code checking itself.
use aes::cipher::{KeyIvInit, StreamCipher};
use hmac::{Hmac, Mac};
use librespot_core::{FileId, SpotifyId, connection::ApCodec};
use librespot_protocol as p;
use num_bigint::BigUint;
use protobuf::{EnumOrUnknown, Message, MessageField};
use rsa::{RsaPrivateKey, pkcs8::DecodePrivateKey};
use sha1::{Digest, Sha1};
use std::collections::HashMap;
use std::io::{BufRead, BufReader, Read, Write};
use std::net::{TcpListener, TcpStream};
use std::sync::atomic::{AtomicU32, Ordering::SeqCst};
use std::sync::{Arc, Mutex};
use std::time::{Duration, SystemTime, UNIX_EPOCH};

type S1 = Hmac<Sha1>;
pub const KEY: [u8; 16] = *b"\x01\x23\x45\x67\x89\xab\xcd\xef\xfe\xdc\xba\x98\x76\x54\x32\x10";
const IV: [u8; 16] = [0x72, 0xe0, 0x67, 0xfb, 0xdd, 0xcb, 0xcf, 0x77, 0xeb, 0xe8, 0xbc, 0x64, 0x3f, 0x63, 0x0d, 0x93];
const PRIME: &str = "ffffffffffffffffc90fdaa22168c234c4c6628b80dc1cd129024e088a67cc74020bbea63b139b22514a08798e3404ddef9519b3cd3a431b302b0a6df25f14374fe1356d6d51c245e485b576625e7ec6f44c42e9a63a3620ffffffffffffffff";

pub struct World {
    pub lib: Mutex<crate::library::Lib>,
    pub sockets: Mutex<Vec<crate::library::Socket>>,
    http: u16,
    ap: u16,
    file: Vec<u8>, // encrypted, with Spotify's header
    key: RsaPrivateKey,
    log: Mutex<std::fs::File>,
    logins: Mutex<HashMap<String, (String, String)>>, // state -> challenge, redirect
    codes: Mutex<HashMap<String, (String, String)>>,  // code -> challenge, redirect
    count: Mutex<HashMap<String, u32>>,
    conns: AtomicU32,
}
pub fn flag(n: &str) -> u32 { std::env::var(n).ok().and_then(|v| v.parse().ok()).unwrap_or(0) }
/// Whether the network is gone: the file named by FAKE_GONE is there.
fn gone() -> bool { std::env::var("FAKE_GONE").map(|f| std::path::Path::new(&f).exists()).unwrap_or(false) }
/// Nothing more comes on this connection, and it stays open.
fn silence() { loop { std::thread::sleep(Duration::from_secs(3600)) } }
/// FAKE_NET is how many milliseconds an answer takes.
fn far(times: u64) { std::thread::sleep(Duration::from_millis(flag("FAKE_NET") as u64 * times)) }
pub fn now() -> i64 { SystemTime::now().duration_since(UNIX_EPOCH).unwrap().as_secs() as i64 }

impl World {
    pub fn say(&self, s: String) { let mut f = self.log.lock().unwrap(); writeln!(f, "{s}").unwrap(); f.flush().unwrap(); }
    /// How many times `what` happened before.
    pub fn nth(&self, what: &str) -> u32 { let mut c = self.count.lock().unwrap(); let n = c.entry(what.into()).or_insert(0); *n += 1; *n - 1 }
}

pub fn gid(n: u8) -> Vec<u8> { let mut v = vec![0x11u8; 16]; v[15] = n; v }
pub fn fid(n: u8) -> Vec<u8> { let mut v = vec![0x22u8; 20]; v[19] = n; v }

pub fn run() {
    let ogg = std::fs::read(std::env::var("FAKE_OGG").expect("FAKE_OGG")).unwrap();
    // Spotify's own first Ogg page: 27 + 1 + 139 = 0xa7 bytes, the gains at 144.
    let mut page = b"OggS\0\x06".to_vec();
    page.extend([0u8; 20]); page.push(1); page.push(139);
    page.push(0x81); page.resize(0xa7, 0x55);
    for (i, f) in [-7.5f32, 0.98, -6.25, 1.01].iter().enumerate() { page[144 + 4 * i..148 + 4 * i].copy_from_slice(&f.to_le_bytes()); }
    page.extend(ogg);
    ctr::Ctr128BE::<aes::Aes128>::new(&KEY.into(), &IV.into()).apply_keystream(&mut page);

    let http = TcpListener::bind("127.0.0.1:0").unwrap();
    let ap = TcpListener::bind("127.0.0.1:0").unwrap();
    let w = Arc::new(World {
        http: http.local_addr().unwrap().port(), ap: ap.local_addr().unwrap().port(), file: page,
        key: RsaPrivateKey::from_pkcs8_pem(include_str!("../key8.pem")).unwrap(),
        log: Mutex::new(std::fs::File::create(std::env::var("FAKE_LOG").expect("FAKE_LOG")).unwrap()),
        lib: Mutex::new(crate::library::Lib::new()), sockets: Default::default(), logins: Default::default(), codes: Default::default(), count: Default::default(), conns: AtomicU32::new(0),
    });
    println!("{} {}", w.http, w.ap); std::io::stdout().flush().unwrap();
    { let w = w.clone(); std::thread::spawn(move || for c in ap.incoming() { let w = w.clone(); std::thread::spawn(move || { let e = accesspoint(&w, c.unwrap()); if let Err(e) = e { w.say(format!("AP end: {e}")) } }); }); }
    for c in http.incoming() { let w = w.clone(); std::thread::spawn(move || { let _ = web(&w, c.unwrap()); }); }
}

// ---- access point

fn read_plain(c: &mut TcpStream, first: usize) -> std::io::Result<Vec<u8>> {
    let mut all = vec![0u8; first + 4]; c.read_exact(&mut all)?;
    let n = u32::from_be_bytes(all[first..].try_into().unwrap()) as usize;
    let at = all.len(); all.resize(n, 0); c.read_exact(&mut all[at..])?; Ok(all)
}

struct Line { c: TcpStream, codec: Box<dyn FnMut(&mut TcpStream) -> std::io::Result<(u8, Vec<u8>)> + Send>, out: Arc<Mutex<(TcpStream, shannon::Shannon, u32)>> }
fn send(out: &Mutex<(TcpStream, shannon::Shannon, u32)>, cmd: u8, data: &[u8]) -> std::io::Result<()> {
    let mut g = out.lock().unwrap();
    let mut b = vec![cmd]; b.extend((data.len() as u16).to_be_bytes()); b.extend(data);
    let n = g.2; g.1.nonce_u32(n); g.2 += 1; g.1.encrypt(&mut b); let mut mac = [0u8; 4]; g.1.finish(&mut mac); b.extend(mac);
    // In two parts, so the client meets a packet that is cut.
    let half = b.len() / 2; g.0.write_all(&b[..half])?; g.0.flush()?; std::thread::sleep(Duration::from_millis(2)); g.0.write_all(&b[half..])
}

fn accesspoint(w: &World, mut c: TcpStream) -> std::io::Result<()> {
    if gone() { return Ok(()) }
    // The port that a network blocks: taken, and never a word.
    if flag("FAKE_AP_SILENT") > 0 && w.nth("ap") + 1 >= flag("FAKE_AP_SILENT") { silence() }
    let _ = ApCodec::new(&[0; 32], &[0; 32]);
    let conn = w.conns.fetch_add(1, SeqCst);
    c.set_nodelay(true)?;
    if conn < flag("FAKE_AP_DEAD") { w.say("AP hung up at once".into()); return Ok(()); }
    let hello = read_plain(&mut c, 2)?;
    assert_eq!(&hello[..2], &[0, 4]);
    let mut m = p::keyexchange::ClientHello::parse_from_bytes(&hello[6..]).unwrap();
    // Our own bytes must be the canonical encoding of that message.
    let same = m.write_to_bytes().unwrap() == hello[6..];
    let gc = m.login_crypto_hello.diffie_hellman.gc().to_vec();
    m.login_crypto_hello.as_mut().unwrap().diffie_hellman.as_mut().unwrap().set_gc(vec![(gc.len() >= 95) as u8]);
    assert_eq!(m.client_nonce().len(), 16); m.set_client_nonce(vec![]);
    w.say(format!("AP hello canonical={same} {m}"));

    let prime = BigUint::parse_bytes(PRIME.as_bytes(), 16).unwrap();
    let secret = BigUint::from_bytes_be(&Sha1::digest(&hello)); // anything not fixed
    let gs = BigUint::from(2u32).modpow(&secret, &prime).to_bytes_be();
    let shared = BigUint::from_bytes_be(&gc).modpow(&secret, &prime).to_bytes_be();
    let mut sig = w.key.sign(rsa::Pkcs1v15Sign::new::<Sha1>(), &Sha1::digest(&gs)).unwrap();
    if flag("FAKE_BAD_SIGNATURE") > 0 { sig[7] ^= 1 }
    let mut r = p::keyexchange::APResponseMessage::new();
    let ch = r.challenge.mut_or_insert_default();
    let dh = ch.login_crypto_challenge.mut_or_insert_default().diffie_hellman.mut_or_insert_default();
    dh.set_gs(gs); dh.set_server_signature_key(0); dh.set_gs_signature(sig);
    ch.fingerprint_challenge.mut_or_insert_default(); ch.pow_challenge.mut_or_insert_default(); ch.crypto_challenge.mut_or_insert_default();
    ch.set_server_nonce(vec![7; 16]); ch.set_padding(vec![0; 30]);
    let body = r.write_to_bytes().unwrap();
    let mut out = ((body.len() + 4) as u32).to_be_bytes().to_vec(); out.extend(&body);
    c.write_all(&out[..9])?; std::thread::sleep(Duration::from_millis(5)); c.write_all(&out[9..])?;

    let mut acc = hello.clone(); acc.extend(&out);
    let mut data = vec![];
    for i in 1u8..6 { let mut h = S1::new_from_slice(&shared).unwrap(); h.update(&acc); h.update(&[i]); data.extend(h.finalize().into_bytes()); }
    let mut h = S1::new_from_slice(&data[..20]).unwrap(); h.update(&acc); let want = h.finalize().into_bytes().to_vec();
    let resp = read_plain(&mut c, 0)?;
    let m = p::keyexchange::ClientResponsePlaintext::parse_from_bytes(&resp[4..]).unwrap();
    let ok = m.login_crypto_response.diffie_hellman.hmac() == &want[..];
    w.say(format!("AP challenge answered right={ok} canonical={} pow={} crypto={}", m.write_to_bytes().unwrap() == resp[4..], m.pow_response.is_some(), m.crypto_response.is_some()));
    if !ok { return Ok(()); }

    let mut rx = shannon::Shannon::new(&data[0x14..0x34]);
    let out = Arc::new(Mutex::new((c.try_clone()?, shannon::Shannon::new(&data[0x34..0x54]), 0u32)));
    let mut n = 0u32;
    let codec = Box::new(move |c: &mut TcpStream| {
        let mut h = [0u8; 3]; c.read_exact(&mut h)?; rx.nonce_u32(n); n += 1; rx.decrypt(&mut h);
        let mut d = vec![0u8; u16::from_be_bytes([h[1], h[2]]) as usize]; c.read_exact(&mut d)?; rx.decrypt(&mut d);
        let mut mac = [0u8; 4]; c.read_exact(&mut mac)?; rx.check_mac(&mac)?; Ok((h[0], d))
    });
    let mut l = Line { c, codec, out };
    let (cmd, d) = (l.codec)(&mut l.c)?;
    assert_eq!(cmd, 0xab);
    far(3);
    let mut m = p::authentication::ClientResponseEncrypted::parse_from_bytes(&d).unwrap();
    let same = m.write_to_bytes().unwrap() == d;
    let typ = m.login_credentials.typ(); let auth = m.login_credentials.auth_data().to_vec();
    m.system_info.as_mut().unwrap().set_system_information_string("SYSINFO".into());
    w.say(format!("AP login canonical={same} {m}"));
    use p::authentication::AuthenticationType as T;
    let mut error = if conn < flag("FAKE_TRY_ANOTHER") { 2 } else { flag("FAKE_LOGIN_ERROR") };
    let good = match typ { T::AUTHENTICATION_SPOTIFY_TOKEN => auth == b"oauth-access", T::AUTHENTICATION_STORED_SPOTIFY_CREDENTIALS => auth == b"\x00stored\xffblob" && m.login_credentials.username() == "fakeuser", _ => false };
    if error == 0 && !good { error = 12 }
    if error != 0 {
        let mut f = p::keyexchange::APLoginFailed::new();
        f.error_code = Some(EnumOrUnknown::from_i32(error as i32));
        f.set_error_description("no".into());
        send(&l.out, 0xad, &f.write_to_bytes().unwrap())?; return Ok(());
    }
    let mut a = p::authentication::APWelcome::new();
    a.set_canonical_username("fakeuser".into());
    a.set_account_type_logged_in(p::authentication::AccountType::Spotify); a.set_credentials_type_logged_in(p::authentication::AccountType::Spotify);
    a.set_reusable_auth_credentials_type(T::AUTHENTICATION_STORED_SPOTIFY_CREDENTIALS);
    a.set_reusable_auth_credentials(b"\x00stored\xffblob".to_vec());
    send(&l.out, 0xac, &a.write_to_bytes().unwrap())?;
    send(&l.out, 0x02, &[9; 336])?;
    send(&l.out, 0x04, &(now() as u32).to_be_bytes())?;
    // Another country or plan from the line with this number on; 0 for never.
    let later = |n: &str| flag(n) > 0 && conn >= flag(n);
    send(&l.out, 0x1b, if later("FAKE_ABROAD_FROM") { b"US" } else { b"DE" })?;
    let kind = if flag("FAKE_FREE") > 0 || later("FAKE_FREE_FROM") { "open" } else { "premium" };
    let filter = flag("FAKE_FILTER");
    send(&l.out, 0x50, format!("<?xml version=\"1.0\" encoding=\"utf-8\"?><products><product><type>{kind}</type><catalogue>premium</catalogue><name>A &amp; B</name><empty/><filter-explicit-content>{filter}</filter-explicit-content><image-url>https://i.scdn.co/image/{{file_id}}</image-url></product></products>").as_bytes())?;
    send(&l.out, 0x1f, &[0; 20])?;
    let life = flag("FAKE_LINE_LIFE") as u64;
    if life > 0 && conn < 3 { let q = l.c.try_clone()?; std::thread::spawn(move || { std::thread::sleep(Duration::from_secs(life)); let _ = q.shutdown(std::net::Shutdown::Both); }); }
    loop {
        let (cmd, d) = (l.codec)(&mut l.c)?;
        match cmd {
            0x49 => { if flag("FAKE_NO_ACK") > w.nth("ack") { w.say("AP pong left unanswered".into()); continue; } w.say(format!("AP pong {}", hex::encode(&d))); send(&l.out, 0x4a, &[0; 4])?; send(&l.out, 0x04, &(now() as u32).to_be_bytes())? }
            0x0c => {
                let k = w.nth("key");
                far(1);
                w.say(format!("AP key request file={} gid={} rest={}", hex::encode(&d[..20]), hex::encode(&d[20..36]), hex::encode(&d[36..])));
                if flag("FAKE_DROP_KEY") > k { w.say("AP dropped the line".into()); let _ = l.c.shutdown(std::net::Shutdown::Both); return Ok(()); }
                if flag("FAKE_KEY_SILENT") > k { w.say("AP key question left unanswered".into()); continue; }
                // From this one on; 0 for never. So the first song opens and later ones don't.
                if flag("FAKE_REFUSE_FROM") > 0 && k >= flag("FAKE_REFUSE_FROM") { let mut a = d[36..40].to_vec(); a.extend([0, 1]); send(&l.out, 0x0e, &a)?; continue; }
                if flag("FAKE_REFUSE_KEY") > k { let mut a = d[36..40].to_vec(); a.extend([0, 1]); send(&l.out, 0x0e, &a)?; continue; }
                let mut a = d[36..40].to_vec(); a.extend(KEY); send(&l.out, 0x0d, &a)?;
            }
            0xb2 => {
                let sl = u16::from_be_bytes([d[0], d[1]]) as usize; let seq = &d[2..2 + sl];
                let at = 2 + sl; let hl = u16::from_be_bytes([d[at + 3], d[at + 4]]) as usize;
                let h = p::mercury::Header::parse_from_bytes(&d[at + 5..at + 5 + hl]).unwrap();
                w.say(format!("AP mercury seq={} flags={} count={} {h}", hex::encode(seq), d[at], u16::from_be_bytes([d[at + 1], d[at + 2]])));
                let mut rh = p::mercury::Header::new(); rh.set_uri(h.uri().into()); rh.set_status_code(if h.uri().contains("missing") { 404 } else { 200 });
                let rh = rh.write_to_bytes().unwrap();
                // Two packets, the payload cut between them.
                let mk = |flags: u8, parts: &[&[u8]]| { let mut o = (seq.len() as u16).to_be_bytes().to_vec(); o.extend(seq); o.push(flags); o.extend((parts.len() as u16).to_be_bytes()); for q in parts { o.extend((q.len() as u16).to_be_bytes()); o.extend(*q); } o };
                send(&l.out, 0xb2, &mk(2, &[&rh, b"hello "]))?; send(&l.out, 0xb2, &mk(1, &[b"mercury"]))?;
            }
            other => w.say(format!("AP packet {other:02x}")),
        }
    }
}

// ---- the web

pub fn reply(c: &mut TcpStream, code: u32, extra: &str, body: &[u8]) -> std::io::Result<()> {
    write!(c, "HTTP/1.1 {code} X\r\nContent-Length: {}\r\n{extra}\r\n", body.len())?;
    // FAKE_PIECES: a longer answer comes in eight pieces with so many milliseconds between them, as over a real network.
    let ms = flag("FAKE_PIECES") as u64;
    if ms == 0 || body.len() < 1000 { return c.write_all(body) }
    for part in body.chunks(body.len().div_ceil(8)) { c.write_all(part)?; c.flush()?; std::thread::sleep(Duration::from_millis(ms)) }
    Ok(())
}
fn dec(s: &str) -> String { let b = s.as_bytes(); let mut o = vec![]; let mut i = 0; while i < b.len() { if b[i] == b'%' { o.push(u8::from_str_radix(&s[i + 1..i + 3], 16).unwrap()); i += 3 } else { o.push(if b[i] == b'+' { b' ' } else { b[i] }); i += 1 } } String::from_utf8(o).unwrap() }
pub fn form(s: &str) -> HashMap<String, String> { s.split('&').filter(|x| !x.is_empty()).map(|q| { let (a, b) = q.split_once('=').unwrap_or((q, "")); (dec(a), dec(b)) }).collect() }

fn web(w: &World, mut c: TcpStream) -> std::io::Result<()> {
    let mut r = BufReader::new(c.try_clone()?);
    loop {
        let mut first = String::new(); if r.read_line(&mut first)? == 0 { return Ok(()); }
        let mut h = HashMap::new();
        loop { let mut l = String::new(); r.read_line(&mut l)?; let l = l.trim_end(); if l.is_empty() { break } let (a, b) = l.split_once(':').unwrap(); h.insert(a.to_lowercase(), b.trim().to_string()); }
        let mut body = vec![0u8; h.get("content-length").and_then(|v| v.parse().ok()).unwrap_or(0)]; r.read_exact(&mut body)?;
        let mut it = first.split_whitespace(); let method = it.next().unwrap().to_string(); let target = it.next().unwrap()[1..].to_string();
        if gone() { return c.shutdown(std::net::Shutdown::Both) }
        let (host, rest) = target.split_once('/').unwrap(); let (path, query) = rest.split_once('?').unwrap_or((rest, ""));
        if host == "mosaic.scdn.co" { w.say(path.to_string()); reply(&mut c, 200, "", b"a picture")?; continue }
        if h.contains_key("sec-websocket-key") { return crate::library::dealer(w, &mut c, &mut r, &h, query); }
        far(1);
        answer(w, &mut c, &method, host, path, query, &h, &body)?;
    }
}

fn hashcash_ok(ctx: &[u8], prefix: &[u8], suffix: &[u8], bits: u32) -> bool {
    let md = Sha1::digest(ctx); let target = i64::from_be_bytes(md[12..20].try_into().unwrap());
    let a = i64::from_be_bytes(suffix[..8].try_into().unwrap()); let b = i64::from_be_bytes(suffix[8..].try_into().unwrap());
    let mut h = Sha1::new(); h.update(prefix); h.update(suffix); let d = h.finalize();
    target.wrapping_add(b) == a && i64::from_be_bytes(d[12..20].try_into().unwrap()).trailing_zeros() >= bits
}

fn answer(w: &World, c: &mut TcpStream, method: &str, host: &str, path: &str, query: &str, h: &HashMap<String, String>, body: &[u8]) -> std::io::Result<()> {
    let q: String = query.split('&').map(|x| if x.starts_with("salt=") { "salt=N".into() } else { x.to_string() }).collect::<Vec<_>>().join("&");
    let mut line = format!("HTTP {method} {host}/{path}?{q}");
    if host.starts_with("audio") { line = format!("HTTP {method} {host}/{path}") }
    if host != "accounts.spotify.com" { for k in ["accept", "authorization", "client-token", "content-type", "user-agent", "range"] { if let Some(v) = h.get(k) { if k == "accept" && v == "*/*" { continue } line += &format!(" | {k}: {}", if k == "user-agent" { v.split("librespot").next().unwrap() } else { v }); } } }
    match host {
        "apresolve.spotify.com" => {
            w.say(line);
            if flag("FAKE_NO_RESOLVE") > 0 { return reply(c, 500, "", b""); }
            let sp = "\"fake-spclient.spotify.com:443\"";
            reply(c, 200, "", format!("{{\"accesspoint\":[{0},{0},{0},{0},{0},{0}],\"dealer\":[\"d.spotify.com:443\"],\"spclient\":[{sp},{sp}]}}", format!("\"127.0.0.1:{}\"", w.ap)).as_bytes())
        }
        "accounts.spotify.com" if path == "authorize" => {
            let f = form(query);
            assert!(f["client_id"] == "65b708073fc0480ea92a077233ca87bd" || (f["client_id"] == "a".repeat(32) && f["redirect_uri"] == "http://127.0.0.1:8989/login")); assert_eq!(f["response_type"], "code"); assert_eq!(f["code_challenge_method"], "S256");
            w.say(format!("HTTP authorize scope={} redirect={} show_dialog={:?}", f["scope"], f["redirect_uri"], f.get("show_dialog")));
            if flag("FAKE_DECLINE") > 0 { return reply(c, 302, &format!("Location: {}?error=access_denied&state={}\r\n", f["redirect_uri"], f["state"]), b""); }
            let code = format!("AQ-code_{}", w.nth("code"));
            w.codes.lock().unwrap().insert(code.clone(), (f["code_challenge"].clone(), f["redirect_uri"].clone()));
            let _ = &w.logins;
            reply(c, 302, &format!("Location: {}?code={code}&state={}\r\n", f["redirect_uri"], f["state"]), b"")
        }
        "accounts.spotify.com" => {
            use base64::Engine;
            let f = form(std::str::from_utf8(body).unwrap());
            assert_eq!(h["content-type"], "application/x-www-form-urlencoded");
            if f["grant_type"] == "refresh_token" { return crate::library::token(w, c, &f, false); }
            let known = w.codes.lock().unwrap().remove(&f["code"]);
            let sum = base64::engine::general_purpose::URL_SAFE_NO_PAD.encode(sha2::Sha256::digest(f["code_verifier"].as_bytes()));
            if f["client_id"] == "a".repeat(32) { return crate::library::token(w, c, &f, known == Some((sum, f["redirect_uri"].clone()))); }
            let ok = f["client_id"] == "65b708073fc0480ea92a077233ca87bd" && f["grant_type"] == "authorization_code" && known == Some((sum, f["redirect_uri"].clone()));
            w.say(format!("HTTP token exchange right={ok} fields={}", f.len()));
            if !ok || flag("FAKE_BAD_GRANT") > 0 { return reply(c, 400, "", b"{\"error\":\"invalid_grant\",\"error_description\":\"secret-in-error\"}"); }
            reply(c, 200, "Content-Type: application/json\r\n", b"{\"access_token\":\"oauth-access\",\"token_type\":\"Bearer\",\"expires_in\":3600,\"refresh_token\":\"oauth-refresh\",\"scope\":\"streaming\"}")
        }
        "api.spotify.com" => crate::library::web(w, c, method, path, query, h, body),
        "api-partner.spotify.com" => crate::library::query(w, c, h, line, body),
        "clienttoken.spotify.com" => {
            use p::clienttoken_http::*;
            let mut m = ClientTokenRequest::parse_from_bytes(body).unwrap(); let same = m.write_to_bytes().unwrap() == body;
            let mut out = ClientTokenResponse::new();
            if m.has_challenge_answers() {
                let s = m.challenge_answers().answers[0].hash_cash().suffix.clone();
                assert_eq!(s, s.to_uppercase());
                let ok = hashcash_ok(&[], b"\xab\xcd\xef\x01", &hex::decode(&s).unwrap(), 11);
                m.mut_challenge_answers().answers[0].mut_hash_cash().suffix = format!("right={ok}");
                w.say(format!("{line} canonical={same} {m}"));
                if !ok { return reply(c, 400, "", b""); }
            } else { w.say(format!("{line} canonical={same} {m}")); }
            if !m.has_challenge_answers() && flag("FAKE_CHALLENGE") > 0 {
                out.response_type = ClientTokenResponseType::RESPONSE_CHALLENGES_RESPONSE.into();
                let ch = out.mut_challenges(); ch.state = "state-1".into();
                let mut one = Challenge::new(); one.type_ = ChallengeType::CHALLENGE_HASH_CASH.into();
                let hc = one.mut_evaluate_hashcash_parameters(); hc.length = 11; hc.prefix = "ABCDEF01".into(); ch.challenges.push(one);
            } else {
                out.response_type = ClientTokenResponseType::RESPONSE_GRANTED_TOKEN_RESPONSE.into();
                let g = out.mut_granted_token(); g.token = "the-client-token".into(); g.expires_after_seconds = 1209600; g.refresh_after_seconds = 1209600;
            }
            reply(c, 200, "", &out.write_to_bytes().unwrap())
        }
        "login5.spotify.com" => {
            use p::login5::*;
            let mut m = LoginRequest::parse_from_bytes(body).unwrap(); let same = m.write_to_bytes().unwrap() == body;
            let solved = m.challenge_solutions.solutions.first().map(|s| hashcash_ok(b"context-1", b"\x01\x02\x03", &s.hashcash().suffix, 12) && m.login_context == b"context-1" && s.hashcash().duration.is_some());
            if solved.is_some() { m.challenge_solutions = MessageField::none(); }
            w.say(format!("{line} canonical={same} solved={solved:?} {m}"));
            let good = m.stored_credential().data == b"\x00stored\xffblob" && m.stored_credential().username == "fakeuser" && h.get("client-token").map(|s| s.as_str()) == Some("the-client-token");
            let mut out = LoginResponse::new();
            if !good { out.set_error(LoginError::INVALID_CREDENTIALS) }
            else if solved == Some(false) { out.set_error(LoginError::BAD_REQUEST) }
            else if solved.is_none() && flag("FAKE_CHALLENGE") > 0 {
                out.login_context = b"context-1".to_vec();
                let mut one = Challenge::new(); let hc = one.mut_hashcash(); hc.prefix = vec![1, 2, 3]; hc.length = 12; out.mut_challenges().challenges.push(one);
            } else { let ok = out.mut_ok(); ok.username = "fakeuser".into(); ok.access_token = format!("login5-{}", w.nth("login5")); ok.access_token_expires_in = 3600; }
            reply(c, 200, "", &out.write_to_bytes().unwrap())
        }
        "fake-spclient.spotify.com" => {
            let auth = h.get("authorization").map(|a| a.starts_with("Bearer login5-")).unwrap_or(false) && h.get("client-token").map(|s| s.as_str()) == Some("the-client-token");
            if !auth { w.say(format!("{line} NOT AUTHORISED")); return reply(c, 401, "", b""); }
            if flag("FAKE_401") > w.nth("spclient") { w.say(format!("{line} -> 401")); return reply(c, 401, "", b""); }
            spclient(w, c, method, path, query, h, line, body)
        }
        // FAKE_PICS: a folder with the covers c01.jpg to c22.jpg.
        "i.scdn.co" if std::env::var("FAKE_PICS").is_ok() => {
            let id = hex::decode(path.rsplit('/').next().unwrap()).unwrap_or(vec![7]);
            let k = id.iter().rev().take(4).enumerate().map(|(i, x)| (*x as usize) << (8 * i)).sum::<usize>() % 22 + 1;
            reply(c, 200, "", &std::fs::read(format!("{}/c{k:02}.jpg", std::env::var("FAKE_PICS").unwrap())).unwrap())
        }
        h2 if h2.starts_with("audio") => {
            let k = w.nth("cdn");
            let range = h.get("range").cloned().unwrap_or_default(); w.say(format!("{line} -> #{k}"));
            if flag("FAKE_CDN_SILENT") > 0 { silence() }
            if flag("FAKE_CDN_NO") > 0 { return reply(c, 403, "", b"no"); }
            if h2 == "audio-dead.spotifycdn.com" { return reply(c, 403, "", b"no"); }
            if flag("FAKE_CDN_FAIL") > 0 && k == flag("FAKE_CDN_FAIL") { return reply(c, 500, "", b""); }
            let (a, b) = range.strip_prefix("bytes=").unwrap().split_once('-').unwrap();
            let a: usize = a.parse().unwrap(); let b = b.parse::<usize>().unwrap().min(w.file.len() - 1);
            if a >= w.file.len() { return reply(c, 416, "", b""); }
            write!(c, "HTTP/1.1 206 X\r\nContent-Length: {}\r\nContent-Range: bytes {a}-{b}/{}\r\n\r\n", b - a + 1, w.file.len())?;
            let ms = flag("FAKE_CDN_SLOW") as u64;
            if flag("FAKE_CDN_CUT") > 0 && k == flag("FAKE_CDN_CUT") { c.write_all(&w.file[a..a + (b - a) / 2])?; let _ = c.shutdown(std::net::Shutdown::Both); return Ok(()); }
            // So many bytes, and then nothing more although the line stays open.
            if flag("FAKE_CDN_STALL") > 0 { let n = (flag("FAKE_CDN_STALL") as usize).saturating_sub(a).min(b - a + 1); c.write_all(&w.file[a..a + n])?; if n < b - a + 1 { silence() } return Ok(()); }
            for part in w.file[a..=b].chunks(16384) { c.write_all(part)?; if ms > 0 { std::thread::sleep(Duration::from_millis(ms)) } }
            Ok(())
        }
        _ => { w.say(format!("{line} UNKNOWN HOST")); reply(c, 404, "", b"") }
    }
}

fn track(n: u8) -> p::metadata::Track {
    use p::metadata::*;
    let mut t = Track::new(); t.set_gid(gid(n)); t.set_name(format!("Song {n} é")); t.set_duration(61_000 + n as i32); t.set_popularity(44); t.set_number(3); t.set_disc_number(1);
    let a = t.album.mut_or_insert_default(); a.set_gid(gid(100)); a.set_name("The Album".into());
    let g = a.cover_group.mut_or_insert_default();
    for (i, z) in [(1u8, 300), (2, 64), (3, 640)] { let mut im = Image::new(); im.set_file_id(fid(200 + i)); im.set_width(z); im.set_height(z); g.image.push(im); }
    for (i, x) in ["First Artist", "Second Artist"].iter().enumerate() { let mut ar = Artist::new(); ar.set_gid(gid(110 + i as u8)); ar.set_name(x.to_string()); t.artist.push(ar); }
    let mut e = ExternalId::new(); e.set_type("isrc".into()); e.set_id("DEX000000001".into()); t.external_id.push(e);
    let file = |i: u8, f: i32| { let mut a = AudioFile::new(); a.set_file_id(fid(i)); a.format = Some(EnumOrUnknown::from_i32(f)); a };
    let formats: &[i32] = match n { 2 => &[], 5 => &[3, 4], _ => &[8, 0, 1, 2, 16, 77] };
    for f in formats { t.file.push(file(n * 10 + *f as u8 % 10, *f)); }
    if n == 2 { let mut z = Track::new(); z.set_gid(gid(3)); t.alternative.push(z); let mut z = Track::new(); z.set_gid(gid(1)); t.alternative.push(z); }
    let mut r = Restriction::new(); r.catalogue_str.push("free".into()); r.set_countries_allowed("".into()); t.restriction.push(r);
    let mut r = Restriction::new(); r.catalogue_str.push("premium".into());
    if n == 3 { r.set_countries_forbidden("FRDEUS".into()) } else if n == 7 { r.set_countries_allowed("FRUS".into()) } else { r.set_countries_allowed("ATDEFR".into()) }
    t.restriction.push(r);
    if n == 4 { t.set_earliest_live_timestamp(4102444800000) }
    if n == 8 { t.set_explicit(true) }
    t
}

fn spclient(w: &World, c: &mut TcpStream, method: &str, path: &str, query: &str, h: &HashMap<String, String>, line: String, body: &[u8]) -> std::io::Result<()> {
    if path == "extended-metadata/v0/extended-metadata" {
        use p::extended_metadata::*;
        let m = BatchedEntityRequest::parse_from_bytes(body).unwrap();
        if m.entity_request.len() < 20 { w.say(format!("{line} canonical={} {m}", m.write_to_bytes().unwrap() == body)); } else { w.say(format!("{line} canonical={} {} records", m.write_to_bytes().unwrap() == body, m.entity_request.len())); assert!(m.entity_request.len() <= 200); }
        let mut out = BatchedExtensionResponse::new(); let mut arr = EntityExtensionDataArray::new();
        arr.extension_kind = EnumOrUnknown::from_i32(10);
        // FAKE_BUSY: so many times each batch gets "502" for all that is in it, though it is there.
        let busy = flag("FAKE_BUSY") > 0 && m.entity_request.len() > 1 && flag("FAKE_BUSY") > w.nth(&format!("records {} {}", m.entity_request[0].entity_uri, m.entity_request.len()));
        for e in &m.entity_request {
            let id = SpotifyId::from_base62(e.entity_uri.rsplit(':').next().unwrap()).unwrap().to_raw();
            let mut d = p::entity_extension_data::EntityExtensionData::new(); d.entity_uri = e.entity_uri.clone();
            let kind = e.query[0].extension_kind.value();
            if busy { d.header.mut_or_insert_default().status_code = 502; arr.extension_data.push(d); continue }
            if let Some(b) = crate::library::record(kind, &id) { d.header.mut_or_insert_default().status_code = 200; d.extension_data.mut_or_insert_default().value = b; arr.extension_data.push(d); continue }
            if kind == 10 && id[..12] == [0x33; 12] && flag("FAKE_MANY") > 0 {
                // Each with a cover, an artist and a file of its own, as in a real list.
                let n = u32::from_be_bytes(id[12..].try_into().unwrap());
                let mut t = track(1); t.set_gid(id.to_vec()); t.set_name(format!("Many {n}")); t.set_duration(313_000);
                t.artist.clear(); let mut ar = p::metadata::Artist::new(); ar.set_gid(gid(110 + (n / 4 % 5) as u8)); ar.set_name(format!("Somebody {}", n / 4)); t.artist.push(ar);
                let wide = |k: u8, n: u32| { let mut v = vec![0x22u8; 20]; v[14] = k; v[16..].copy_from_slice(&n.to_be_bytes()); v };
                let al = t.album.mut_or_insert_default(); al.set_gid(gid(100 + (n / 4 % 10) as u8)); al.set_name(format!("Record {}", n / 4));
                for (k, im) in al.cover_group.mut_or_insert_default().image.iter_mut().enumerate() { im.set_file_id(wide(k as u8 + 1, n / 4)); }
                for (k, f) in t.file.iter_mut().enumerate() { f.set_file_id(wide(10 + k as u8, n)); }
                d.header.mut_or_insert_default().status_code = 200; d.extension_data.mut_or_insert_default().value = t.write_to_bytes().unwrap(); arr.extension_data.push(d); continue
            }
            if kind == 10 && id[..12] == [0x33; 12] { let mut t = p::metadata::Track::new(); t.set_gid(id.to_vec()); t.set_name(format!("Many {}", u32::from_be_bytes(id[12..].try_into().unwrap()))); t.set_duration(1000); let mut al = p::metadata::Album::new(); let n = id[15] / 3; al.set_name("Many".into()); let mut im = p::metadata::Image::new(); im.set_file_id(fid(n)); im.set_width(300); al.cover_group.mut_or_insert_default().image.push(im); t.album = MessageField::some(al); d.extension_data.mut_or_insert_default().value = t.write_to_bytes().unwrap(); arr.extension_data.push(d); continue }
            if kind == 10 && id[..15] == gid(0)[..15] && id[15] < 90 {
                d.header.mut_or_insert_default().status_code = 200;
                let any = d.extension_data.mut_or_insert_default(); any.type_url = "type.googleapis.com/spotify.metadata.Track".into(); any.value = track(id[15]).write_to_bytes().unwrap();
            } else if kind == 12 {
                d.header.mut_or_insert_default().status_code = 200;
                let mut ep = p::metadata::Episode::new(); ep.set_gid(id.to_vec()); ep.set_name("An Episode".into()); ep.set_duration(99_000); let mut s = p::metadata::Show::new(); s.set_name("The Show".into()); ep.show = MessageField::some(s);
                let mut a = p::metadata::AudioFile::new(); a.set_file_id(fid(1)); a.format = Some(EnumOrUnknown::from_i32(0)); ep.audio.push(a);
                let any = d.extension_data.mut_or_insert_default(); any.value = ep.write_to_bytes().unwrap();
            } else { d.header.mut_or_insert_default().status_code = 404; }
            arr.extension_data.push(d);
        }
        out.extended_metadata.push(arr);
        return reply(c, 200, "", &out.write_to_bytes().unwrap());
    }
    if let Some(hexid) = path.strip_prefix("storage-resolve/files/audio/interactive/") {
        w.say(line);
        if flag("FAKE_ADDRESS_SILENT") > 0 { silence() }
        let _ = FileId::from(&fid(1)[..]);
        if hexid.len() != 40 { return reply(c, 400, "", b""); }
        let mut m = p::storage_resolve::StorageResolveResponse::new();
        m.fileid = hex::decode(hexid).unwrap();
        let t = now();
        m.cdnurl = vec![
            format!("https://audio-old.spotifycdn.com/audio/{hexid}?verify={}-abc%2Fdef%3D", t - 10),
            format!("https://audio-dead.spotifycdn.com/audio/{hexid}?__token__=exp={}~hmac=00ff", t + 86400),
            format!("https://audio-fa.scdn.co/audio/{hexid}?{}_c2lnbmF0dXJl", t + 86400)];
        return reply(c, 200, "", &m.write_to_bytes().unwrap());
    }
    use crate::library as l;
    if path.starts_with("playlist/v2/") { return l::lists(w, c, method, path, query, line, body); }
    if path.starts_with("collection/v2/") { return l::sets(w, c, path, line, body); }
    if path.starts_with("playlist-permission/") { return l::permission(w, c, method, path, line, body); }
    if path.starts_with("connect-state/") { return l::connect(w, c, method, path, h, line, body); }
    w.say(line);
    if path.starts_with("color-lyrics/v2/track/") {
        if path.ends_with(&SpotifyId::from_raw(&gid(8)).unwrap().to_base62()) { return reply(c, 404, "", b""); }
        return reply(c, 200, "", r#"{"lyrics":{"syncType":"LINE_SYNCED","lines":[{"startTimeMs":"960","words":"One \"line\"","syllables":[],"endTimeMs":"0"},{"startTimeMs":"4020","words":"Zwei é \u266a","syllables":[],"endTimeMs":"0"}],"provider":"MusixMatch","providerLyricsId":"1","providerDisplayName":"Musixmatch","syncLyricsUri":"","isDenseTypeface":false,"alternatives":[],"language":"en","isRtlLanguage":false,"fullscreenAction":"FULLSCREEN_LYRICS"},"colors":{"background":-9079435,"text":-16777216,"highlightText":-1},"hasVocalRemoval":false}"#.as_bytes());
    }
    if path.starts_with("user-profile-view/") { return reply(c, 200, "", format!("{{\"name\":\"Name of {}\"}}", path.rsplit('/').next().unwrap()).as_bytes()); }
    if path == "recently-played/v3/user/fakeuser/recently-played" { return reply(c, 200, "", format!("{{\"playContexts\":[{{\"uri\":\"spotify:playlist:37i9dQZF1DXbIbVYph0Zr5\",\"lastPlayedTime\":1700000000000}},{{\"uri\":\"spotify:album:{}\",\"lastPlayedTime\":1690000000000}}]}}", crate::library::b62(&gid(100))).as_bytes()); }
    if path.starts_with("inspiredby-mix/v2/seed_to_playlist/spotify:") { if flag("FAKE_NO_MIX") > 0 { return reply(c, 404, "", b""); } return reply(c, 200, "", b"{\"total\":1,\"mediaItems\":[{\"uri\":\"spotify:playlist:37i9dQZF1DXbIbVYph0Zr6\"}]}"); }
    if let Some(u) = path.strip_prefix("context-resolve/v1/") {
        let id = |n| SpotifyId::from_raw(&gid(n)).unwrap().to_base62();
        assert!(u.starts_with("spotify:search:") || u.starts_with("spotify:station:"), "{u}");
        return reply(c, 200, "", format!("{{\"uri\":\"{u}\",\"url\":\"context://{u}\",\"metadata\":{{}},\"pages\":[{{\"tracks\":[{{\"uri\":\"spotify:track:{}\",\"uid\":\"a\",\"metadata\":{{}}}},{{\"uri\":\"spotify:track:{}\"}}]}},{{\"pageUrl\":\"hm://x\"}}]}}", id(1), id(8)).replace("\"uri\":\"spotify:track:0wcFtOGNXQnQFZ8QRh12U8\"}]", &format!("\"uri\":\"{}\"}},{}]", crate::library::song(8), (20..25).map(|n| format!("{{\"uri\":\"{}\"}}", crate::library::song(n))).collect::<Vec<_>>().join(","))).as_bytes());
    }
    let _ = method;
    reply(c, 404, "", b"")
}
