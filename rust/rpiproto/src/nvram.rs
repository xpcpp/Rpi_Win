//! Firmware NVRAM text -> binary image (simplified brcmf_fw_nvram_strip).

fn nv_char(c: u8) -> bool {
    (0x20..0x7f).contains(&c) && c != b'#'
}

fn push(out: &mut [u8], n: &mut usize, v: &[u8]) -> Option<()> {
    let end = n.checked_add(v.len())?;
    out.get_mut(*n..end)?.copy_from_slice(v);
    *n = end;
    Some(())
}

/// Writes NUL separated "key=value" entries, padding and the length token.
/// `None` if there is no entry or `out` is too small.
pub fn build(input: &[u8], out: &mut [u8]) -> Option<usize> {
    let mut n = 0usize;
    let mut boardrev = false;
    for line in input.split(|&c| c == b'\n') {
        let start = line.iter().position(|&c| c != b' ' && nv_char(c) || c == b'#');
        let Some(line) = start.and_then(|s| line.get(s..)) else { continue };
        let Some(eq) = line.iter().position(|&c| c == b'=') else { continue };
        let key = line.get(..eq)?;
        if key.is_empty() || !key.iter().all(|&c| nv_char(c) && c != b' ') || key.starts_with(b"RAW1") {
            continue;
        }
        let end = line.iter().skip(eq + 1).position(|&c| !nv_char(c)).map_or(line.len(), |p| eq + 1 + p);
        boardrev |= key.starts_with(b"boardrev");
        push(out, &mut n, line.get(..end)?)?;
        push(out, &mut n, &[0])?;
    }
    if n == 0 {
        return None;
    }
    if !boardrev {
        push(out, &mut n, b"boardrev=0xff\0")?;
    }
    let padded = (n + 1 + 3) & !3;
    while n < padded {
        push(out, &mut n, &[0])?;
    }
    let words = (n / 4) as u32;
    let token = (!words << 16) | (words & 0xFFFF);
    push(out, &mut n, &token.to_le_bytes())?;
    Some(n)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn strips_and_tokens() {
        let mut o = [0xEEu8; 64];
        let n = build(b"# c\r\n  a=1 # x\r\njunk\nRAW1=2\n", &mut o).unwrap();
        assert!(o[..n].starts_with(b"a=1 \0boardrev=0xff\0"));
        assert_eq!(n % 4, 0);
        let words = (n as u32 - 4) / 4;
        assert_eq!(o[n - 4..n], ((!words << 16) | words).to_le_bytes());
        assert!(build(b"# only\n", &mut o).is_none());
        assert!(build(b"a=1\n", &mut [0u8; 8]).is_none());
    }
}
