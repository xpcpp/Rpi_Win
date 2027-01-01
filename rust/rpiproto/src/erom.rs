//! Backplane EROM walker (port of brcmf_chip_dmp_erom_scan).

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Core {
    pub id: u32,
    pub base: u32,
    pub wrap: u32,
    pub rev: u32,
}

fn desc(v: u32) -> u32 {
    let t = v & 0xF;
    if t & !0x8 == 0x5 { 0x5 } else { t }
}

/// Register and wrapper base of the component starting at `*i`.
fn reg_addr(w: &[u32], i: &mut usize) -> Option<(u32, u32)> {
    let mut next = || {
        let v = w.get(*i).copied();
        *i += 1;
        v
    };
    let first = desc(next()?);
    // master port -> MWRAP (3); slave address first -> SWRAP (2)
    let wraptype = match first {
        0x3 => 3,
        0x5 => 2,
        _ => {
            *i -= 1;
            return None;
        }
    };
    if first == 0x5 {
        *i -= 1;
    }
    let (mut base, mut wrap) = (0, 0);
    while base == 0 || wrap == 0 {
        let v = loop {
            let v = *w.get(*i)?;
            *i += 1;
            match desc(v) {
                0x5 => break v,
                // next component (or end of table) reached
                0x1 | 0xF => {
                    *i -= 1;
                    return (desc(v) == 0x1).then_some((base, wrap));
                }
                _ => {}
            }
        };
        if v & 0x8 != 0 {
            *i += 1;
        }
        let sztype = (v & 0x30) >> 4;
        if sztype == 3 {
            let size = *w.get(*i)?;
            *i += 1;
            if size & 0x8 != 0 {
                *i += 1;
            }
        }
        if sztype > 1 {
            continue;
        }
        let stype = (v & 0xC0) >> 6;
        if base == 0 && stype == 0 {
            base = v & 0xFFFF_F000;
        }
        if wrap == 0 && stype == wraptype {
            wrap = v & 0xFFFF_F000;
        }
    }
    Some((base, wrap))
}

/// Fills `out` with the cores found in the raw table, returns how many.
pub fn scan(w: &[u32], out: &mut [Core]) -> usize {
    let (mut i, mut n) = (0usize, 0usize);
    while let Some(&v) = w.get(i) {
        i += 1;
        if desc(v) == 0xF {
            break;
        }
        if v & 1 == 0 || desc(v) != 0x1 {
            continue;
        }
        let id = (v & 0x000F_FF00) >> 8;
        let Some(&b) = w.get(i) else { break };
        i += 1;
        if b & 0xF != 0x1 {
            break;
        }
        let ports = ((b & 0x0007_C000) >> 14) + ((b & 0x00F8_0000) >> 19);
        if ports == 0 && id != 0x827 && id != 0x840 {
            continue;
        }
        if let Some((base, wrap)) = reg_addr(w, &mut i) {
            let Some(slot) = out.get_mut(n) else { break };
            *slot = Core { id, base, wrap, rev: b >> 24 };
            n += 1;
        }
    }
    n
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn one_core() {
        let table = [
            0x0008_3E01,           // component id 0x83E
            0x0900_4001,           // 1 master wrapper, rev 9
            0x0000_0003,           // master port
            0x1800_2005,           // registers, 4K
            0x1810_20C5,           // master wrapper
            0x0000_000F,           // end
        ];
        let mut o = [Core::default(); 4];
        assert_eq!(scan(&table, &mut o), 1);
        assert_eq!(o[0], Core { id: 0x83E, base: 0x1800_2000, wrap: 0x1810_2000, rev: 9 });
        assert_eq!(scan(&table[..3], &mut o), 0);
    }
}
