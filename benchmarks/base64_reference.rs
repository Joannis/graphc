// Independent standalone reference for the generated conformance corpus.
use std::io::{self, Read, Write};

const MAX_INPUT: usize = 12 * 1024 * 1024;

fn symbol(index: usize) -> u8 {
    match index {
        0..=25 => b'A' + index as u8,
        26..=51 => b'a' + (index - 26) as u8,
        52..=61 => b'0' + (index - 52) as u8,
        62 => b'+',
        63 => b'/',
        _ => unreachable!("six-bit index"),
    }
}

fn main() -> io::Result<()> {
    let mut input = Vec::new();
    io::stdin()
        .take((MAX_INPUT + 1) as u64)
        .read_to_end(&mut input)?;
    if input.len() > MAX_INPUT {
        return Err(io::Error::new(io::ErrorKind::InvalidInput, "input too large"));
    }

    let mut encoded = Vec::with_capacity(input.len().div_ceil(3) * 4);
    for chunk in input.chunks(3) {
        let a = usize::from(chunk[0]);
        let b = usize::from(*chunk.get(1).unwrap_or(&0));
        let c = usize::from(*chunk.get(2).unwrap_or(&0));
        encoded.push(symbol(a >> 2));
        encoded.push(symbol((a & 3) << 4 | b >> 4));
        encoded.push(if chunk.len() > 1 {
            symbol((b & 15) << 2 | c >> 6)
        } else {
            b'='
        });
        encoded.push(if chunk.len() == 3 { symbol(c & 63) } else { b'=' });
    }
    io::stdout().write_all(&encoded)
}
