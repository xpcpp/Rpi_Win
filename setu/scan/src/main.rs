//! SETU-81 Phase 0: count instructions in ARM64 PE images that an ARMv8.0 Cortex-A72 cannot run.
use std::collections::BTreeMap;

pub fn classify(w: u32) -> Option<&'static str> {
    if (w & 0x3F20_0C00) == 0x3820_0000 {
        let (o3, opc) = ((w >> 15) & 1, (w >> 12) & 7);
        return Some(match (o3, opc) {
            (0, _) => "lse.ldop",
            (1, 0) => "lse.swp",
            (1, 4) => "v83.ldapr",
            _ => "other.atomic",
        });
    }
    if (w & 0x3FA0_7C00) == 0x08A0_7C00 { return Some("lse.cas"); }
    if (w & 0xBFA0_7C00) == 0x0820_7C00 { return Some("lse.casp"); }
    if (w & 0x3FBF_FC00) == 0x089F_7C00 { return Some("v81.lor"); }
    if (w & 0xBF20_F400) == 0x2E00_8400 || (w & 0xFF20_F400) == 0x7E00_8400 { return Some("v81.rdm"); }
    if (w & 0xFFFF_F0FF) == 0xD500_409F || (w & 0xFFD_FFFE0) == 0xD518_4260 { return Some("v81.pan"); }
    if (w & 0xFFFF_F0FF) == 0xD500_407F { return Some("v82.uao"); }
    if (w & 0xFFFF_FFE0) == 0xD50B_7C20 { return Some("v82.dc_cvap"); }
    if w == 0xD65F_0BFF || w == 0xD65F_0FFF || (w & 0xFE9F_F800) == 0xD61F_0800 { return Some("v83.pauth_branch"); }
    if (w & 0xFFFF_FFE0) == 0xD538_0600 { return Some("info.read_isar0"); }
    None
}

fn u16le(b: &[u8], o: usize) -> u32 { b.get(o..o + 2).map_or(0, |s| u16::from_le_bytes([s[0], s[1]]) as u32) }
fn u32le(b: &[u8], o: usize) -> u32 { b.get(o..o + 4).map_or(0, |s| u32::from_le_bytes([s[0], s[1], s[2], s[3]])) }

struct Sec { va: u32, vsize: u32, raw: u32, rawsize: u32, exec: bool }

fn scan(b: &[u8]) -> Option<(BTreeMap<&'static str, (u32, u32)>, usize, u32)> {
    let pe = u32le(b, 0x3C) as usize;
    if b.get(pe..pe + 4)? != b"PE\0\0" || u16le(b, pe + 4) != 0xAA64 { return None; }
    let nsec = u16le(b, pe + 6) as usize;
    let opt = pe + 24;
    let secs: Vec<Sec> = (0..nsec).map(|i| {
        let h = opt + u16le(b, pe + 20) as usize + i * 40;
        Sec { vsize: u32le(b, h + 8), va: u32le(b, h + 12), rawsize: u32le(b, h + 16), raw: u32le(b, h + 20), exec: u32le(b, h + 36) & 0x2000_0000 != 0 }
    }).collect();
    let off = |rva: u32| secs.iter().find(|s| rva >= s.va && rva - s.va < s.rawsize).map(|s| (s.raw + rva - s.va) as usize);
    // exception directory (.pdata) -> function ranges, to separate code from data in code sections
    let (ex_rva, ex_size) = (u32le(b, opt + 112 + 24), u32le(b, opt + 112 + 28));
    let mut funcs: Vec<(u32, u32)> = Vec::new();
    if let Some(o) = off(ex_rva) {
        for i in 0..(ex_size / 8) as usize {
            let (begin, data) = (u32le(b, o + i * 8), u32le(b, o + i * 8 + 4));
            let len = if data & 3 != 0 { ((data >> 2) & 0x7FF) * 4 } else { off(data).map_or(0, |x| (u32le(b, x) & 0x3FFFF) * 4) };
            if begin != 0 && len != 0 { funcs.push((begin, begin.saturating_add(len))); }
        }
    }
    funcs.sort_unstable();
    let inside = |rva: u32| { let i = funcs.partition_point(|f| f.0 <= rva); i > 0 && rva < funcs[i - 1].1 };
    let mut res: BTreeMap<&'static str, (u32, u32)> = BTreeMap::new();
    let mut words = 0u32;
    for s in secs.iter().filter(|s| s.exec) {
        let n = s.rawsize.min(if s.vsize == 0 { s.rawsize } else { s.vsize });
        for d in (0..n & !3).step_by(4) {
            words += 1;
            if let Some(k) = classify(u32le(b, (s.raw + d) as usize)) {
                let e = res.entry(k).or_default();
                e.0 += 1;
                if inside(s.va + d) { e.1 += 1; }
            }
        }
    }
    Some((res, funcs.len(), words))
}

fn main() {
    println!("file\tfunctions\tcode_words\tclass\ttotal\tin_pdata_functions");
    for path in std::env::args().skip(1) {
        let Ok(b) = std::fs::read(&path) else { eprintln!("read failed: {path}"); continue };
        match scan(&b) {
            None => eprintln!("not an ARM64 PE: {path}"),
            Some((res, nf, words)) => {
                if res.is_empty() { println!("{path}\t{nf}\t{words}\tnone\t0\t0"); }
                for (k, (t, f)) in res { println!("{path}\t{nf}\t{words}\t{k}\t{t}\t{f}"); }
            }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::classify;
    #[test]
    fn matches_real_assembler() {
        // assembled by GNU as on the CI runner, see build.rs-free test below
        let out = std::env::temp_dir().join("setu_t.o");
        let src = std::env::temp_dir().join("setu_t.s");
        let cases: &[(&str, Option<&str>)] = &[
            ("ldadd x1, x0, [x2]", Some("lse.ldop")), ("ldsetalb w1, w0, [sp]", Some("lse.ldop")),
            ("stadd w1, [x2]", Some("lse.ldop")), ("swpal w0, w1, [x2]", Some("lse.swp")),
            ("casal w1, w2, [x0]", Some("lse.cas")), ("casb w1, w2, [x0]", Some("lse.cas")), ("cas x1, x2, [sp]", Some("lse.cas")),
            ("caspal x0, x1, x2, x3, [x4]", Some("lse.casp")), ("casp w0, w1, w2, w3, [x4]", Some("lse.casp")),
            ("ldapr x0, [x1]", Some("v83.ldapr")), ("stllr w0, [x1]", Some("v81.lor")), ("ldlar x0, [x1]", Some("v81.lor")),
            ("msr pan, #1", Some("v81.pan")), ("mrs x3, pan", Some("v81.pan")), ("msr pan, x3", Some("v81.pan")),
            ("msr uao, #0", Some("v82.uao")), ("dc cvap, x0", Some("v82.dc_cvap")),
            ("retaa", Some("v83.pauth_branch")), ("blraaz x3", Some("v83.pauth_branch")),
            ("sqrdmlah v0.4s, v1.4s, v2.4s", Some("v81.rdm")), ("mrs x0, id_aa64isar0_el1", Some("info.read_isar0")),
            ("ldxr x0, [x1]", None), ("ldaxp x0, x1, [x2]", None), ("stlxp w3, x0, x1, [x2]", None), ("stlr w0, [x1]", None),
            ("ldar x0, [x1]", None), ("ldr x0, [x1, x2]", None), ("ret", None), ("br x17", None), ("paciasp", None), ("nop", None),
        ];
        let text: String = cases.iter().map(|c| format!("{}\n", c.0)).collect();
        std::fs::write(&src, text).unwrap();
        let ok = std::process::Command::new("as").args(["-march=armv8.4-a+rdma", "-o"]).arg(&out).arg(&src).status().unwrap();
        assert!(ok.success());
        let bin = std::env::temp_dir().join("setu_t.bin");
        assert!(std::process::Command::new("objcopy").args(["-O", "binary", "-j", ".text"]).arg(&out).arg(&bin).status().unwrap().success());
        let code = std::fs::read(bin).unwrap();
        assert_eq!(code.len(), cases.len() * 4);
        for (i, c) in cases.iter().enumerate() {
            assert_eq!(classify(super::u32le(&code, i * 4)), c.1, "{}", c.0);
        }
    }
}
