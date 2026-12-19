// Mirrors tests/bench/jsonlit.nife: 100k-element JSON array of true/null,
// validated 20 times. Full recursive-descent validator equivalent to Json.IsValidBytes
// (std-only; Rust std has no JSON parser).
use std::hint::black_box;

struct Parser<'a> {
    b: &'a [u8],
    i: usize,
    depth: usize,
}

impl<'a> Parser<'a> {
    fn skip_ws(&mut self) {
        while self.i < self.b.len()
            && matches!(self.b[self.i], b' ' | b'\t' | b'\n' | b'\r')
        {
            self.i += 1;
        }
    }

    fn literal(&mut self, text: &[u8]) -> bool {
        if self.b[self.i..].starts_with(text) {
            self.i += text.len();
            true
        } else {
            false
        }
    }

    fn string(&mut self) -> bool {
        self.i += 1; // opening quote
        while self.i < self.b.len() {
            let c = self.b[self.i];
            if c == b'"' {
                self.i += 1;
                return true;
            }
            if c == b'\\' {
                self.i += 1;
                if self.i >= self.b.len() {
                    return false;
                }
                match self.b[self.i] {
                    b'"' | b'\\' | b'/' | b'b' | b'f' | b'n' | b'r' | b't' => self.i += 1,
                    b'u' => {
                        if self.i + 4 >= self.b.len() {
                            return false;
                        }
                        for k in 1..=4 {
                            if !self.b[self.i + k].is_ascii_hexdigit() {
                                return false;
                            }
                        }
                        self.i += 5;
                    }
                    _ => return false,
                }
            } else if c < 0x20 {
                return false;
            } else if c < 0x80 {
                self.i += 1;
            } else {
                let rest = &self.b[self.i..];
                let len = match c {
                    0xC2..=0xDF => 2,
                    0xE0..=0xEF => 3,
                    0xF0..=0xF4 => 4,
                    _ => return false,
                };
                if rest.len() < len || std::str::from_utf8(&rest[..len]).is_err() {
                    return false;
                }
                self.i += len;
            }
        }
        false
    }

    fn number(&mut self) -> bool {
        if self.i < self.b.len() && self.b[self.i] == b'-' {
            self.i += 1;
        }
        if self.i >= self.b.len() {
            return false;
        }
        if self.b[self.i] == b'0' {
            self.i += 1;
        } else if self.b[self.i].is_ascii_digit() {
            while self.i < self.b.len() && self.b[self.i].is_ascii_digit() {
                self.i += 1;
            }
        } else {
            return false;
        }
        if self.i < self.b.len() && self.b[self.i] == b'.' {
            self.i += 1;
            let start = self.i;
            while self.i < self.b.len() && self.b[self.i].is_ascii_digit() {
                self.i += 1;
            }
            if self.i == start {
                return false;
            }
        }
        if self.i < self.b.len() && matches!(self.b[self.i], b'e' | b'E') {
            self.i += 1;
            if self.i < self.b.len() && matches!(self.b[self.i], b'+' | b'-') {
                self.i += 1;
            }
            let start = self.i;
            while self.i < self.b.len() && self.b[self.i].is_ascii_digit() {
                self.i += 1;
            }
            if self.i == start {
                return false;
            }
        }
        true
    }

    fn array(&mut self) -> bool {
        if self.depth >= 64 {
            return false;
        }
        self.depth += 1;
        self.i += 1;
        self.skip_ws();
        if self.i < self.b.len() && self.b[self.i] == b']' {
            self.i += 1;
            self.depth -= 1;
            return true;
        }
        loop {
            if !self.value() {
                return false;
            }
            self.skip_ws();
            if self.i >= self.b.len() {
                return false;
            }
            match self.b[self.i] {
                b',' => {
                    self.i += 1;
                    self.skip_ws();
                }
                b']' => {
                    self.i += 1;
                    self.depth -= 1;
                    return true;
                }
                _ => return false,
            }
        }
    }

    fn object(&mut self) -> bool {
        if self.depth >= 64 {
            return false;
        }
        self.depth += 1;
        self.i += 1;
        self.skip_ws();
        if self.i < self.b.len() && self.b[self.i] == b'}' {
            self.i += 1;
            self.depth -= 1;
            return true;
        }
        loop {
            self.skip_ws();
            if self.i >= self.b.len() || self.b[self.i] != b'"' || !self.string() {
                return false;
            }
            self.skip_ws();
            if self.i >= self.b.len() || self.b[self.i] != b':' {
                return false;
            }
            self.i += 1;
            if !self.value() {
                return false;
            }
            self.skip_ws();
            if self.i >= self.b.len() {
                return false;
            }
            match self.b[self.i] {
                b',' => {
                    self.i += 1;
                    self.skip_ws();
                }
                b'}' => {
                    self.i += 1;
                    self.depth -= 1;
                    return true;
                }
                _ => return false,
            }
        }
    }

    fn value(&mut self) -> bool {
        self.skip_ws();
        if self.i >= self.b.len() {
            return false;
        }
        match self.b[self.i] {
            b'"' => self.string(),
            b't' => self.literal(b"true"),
            b'f' => self.literal(b"false"),
            b'n' => self.literal(b"null"),
            b'[' => self.array(),
            b'{' => self.object(),
            b'-' | b'0'..=b'9' => self.number(),
            _ => false,
        }
    }
}

fn is_valid(data: &[u8]) -> bool {
    let mut p = Parser {
        b: data,
        i: 0,
        depth: 0,
    };
    p.skip_ws();
    if !p.value() {
        return false;
    }
    p.skip_ws();
    p.i == data.len()
}

fn main() {
    let mut text = vec![0u8; 500_001];
    text[0] = b'[';
    let mut pos = 1usize;
    for k in 0..100_000u32 {
        if (k & 2) == 0 {
            text[pos..pos + 4].copy_from_slice(b"true");
        } else {
            text[pos..pos + 4].copy_from_slice(b"null");
        }
        pos += 4;
        if k < 99_999 {
            text[pos] = b',';
            pos += 1;
        }
    }
    text[pos] = b']';
    assert_eq!(pos + 1, text.len());
    let text = black_box(text);
    let mut ok = true;
    let mut round = 0;
    while round < 20 {
        if !is_valid(&text) {
            ok = false;
        }
        round += 1;
    }
    println!("{}", ok);
}
