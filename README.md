**Classification: INTERNAL**

# phoenix

[![CI](https://github.com/maulana1k/phoenix/actions/workflows/ci.yml/badge.svg)](https://github.com/maulana1k/phoenix/actions/workflows/ci.yml)
![C11](https://img.shields.io/badge/C-11-blue) ![License: MIT](https://img.shields.io/badge/license-MIT-green)

**An archiver that repairs its own damage.** phoenix compresses a file and adds a layer of error-correcting
code, the same family of math used in CDs, QR codes and deep-space radio. If the archive later suffers bit
rot, bad sectors, a partial overwrite or a cut-off download, phoenix still gets back the exact original, byte for byte.

```console
$ phoenix c backup.tar backup.phx
2493885 -> 1069008 bytes (42.9%, includes 12.5% RS parity)

$ phoenix corrupt backup.phx 20000 scatter        # simulate 1% byte damage
$ phoenix d backup.phx restored.tar
codewords 7936, bytes repaired 19905, unrepairable codewords 0
$ cmp backup.tar restored.tar && echo identical
identical
```

One flipped byte breaks a `.gz` file (`gzip: uncompress failed`). phoenix shrugs it off.

- About 1,000 lines of C11, no dependencies beyond libc and POSIX
- Never writes output it cannot verify: a CRC-32C checks every decoded file
- Writes atomically (temp file, then `fsync`, then `rename`): a crash never leaves a half-written target
- Works in pipelines through `-` for stdin and stdout

## Contents

- [Install](#install) · [Usage](#usage) · [How it works](#how-it-works) · [Benchmarks](#benchmarks)
- [Guarantees and limits](#guarantees-and-limits) · [File format](#file-format) · [Development](#development)

## Install

```sh
git clone https://github.com/maulana1k/phoenix.git
cd phoenix
make                 # builds ./phoenix
make test            # self-test under ASan/UBSan + end-to-end damage tests
sudo make install    # optional: /usr/local/bin (override with PREFIX=...)
```

It needs a C11 compiler (gcc or clang) and runs on Linux and macOS.

## Usage

| Command | What it does |
|---|---|
| `phoenix c <in> <out.phx>` | Compress and protect |
| `phoenix d <in.phx> <out>` | Repair in memory, decompress, verify |
| `phoenix verify <in.phx>` | Check integrity and report damage; writes nothing |
| `phoenix repair <in.phx> <out.phx>` | Rewrite a damaged archive as a clean one, so damage does not pile up |
| `phoenix corrupt <file> <n> burst\|scatter [seed]` | Deliberately damage a file (for testing) |
| `phoenix selftest` | Run the built-in tests |
| `phoenix version` | Print the version |

Use `-` for stdin or stdout:

```sh
tar c photos/ | phoenix c - photos.phx
phoenix d photos.phx - | tar x
```

Exit codes: `0` success, `1` failure (including damage beyond repair), `2` usage error.

**Tip:** run `phoenix verify` on your archives from time to time, and `phoenix repair` when it reports
repaired bytes. Damage is repairable as long as it stays within the limits, so fixing it early keeps it from accumulating.

## How it works

```
pack    raw ─▶ LZ77 ─▶ rANS ─▶ payload + CRC-32C ─▶ Reed-Solomon (255,223) ─▶ interleave ─▶ .phx
unpack  .phx ─▶ header vote ─▶ de-interleave ─▶ Berlekamp-Massey + Chien + Forney ─▶ rANS⁻¹ ─▶ LZ77⁻¹ ─▶ CRC check
```

| Layer | Source | Idea |
|---|---|---|
| Finite field | [`gf256.c`](src/gf256.c) | Bytes are elements of GF(2⁸) = GF(2)[x]/(x⁸+x⁴+x³+x²+1). Because α = x is a generator, multiplication becomes addition of logarithms mod 255, done by table lookup. |
| Error correction | [`rs.c`](src/rs.c) | **Reed-Solomon** RS(255,223): every 223 data bytes get 32 parity bytes, enough to fix any 16 bad bytes. Decoding computes syndromes, then **Berlekamp-Massey** finds the error-locator polynomial Λ, **Chien search** finds its roots (where the errors are), and **Forney's formula** finds the error values. |
| Burst protection | [`container.c`](src/container.c) | Codewords are **interleaved** 32 deep, so a run of consecutive bad bytes is spread across 32 codewords. Any burst of up to 512 bytes per 8,160-byte group is fixable. |
| Header | [`container.c`](src/container.c) | Stored 3 times and rebuilt by **bitwise majority vote**, maj(a,b,c) = ab ∨ ac ∨ bc, then checked by CRC. |
| Compression | [`lz.c`](src/lz.c) | **LZ77** with hash chains and Knuth multiplicative hashing; replaces repeats with (offset, length) back-references. |
| Entropy coding | [`rans.c`](src/rans.c) | **rANS** (range Asymmetric Numeral Systems, Duda 2013), the coder family used by Zstandard and modern codecs. |
| Integrity | [`crc32c.c`](src/crc32c.c) | **CRC-32C**: polynomial division over GF(2); catches the rare case where error correction "repairs" into the wrong data. |

## Benchmarks

Measured on an Apple Silicon Mac with `make` defaults (`-O2`), single thread, wall-clock time.
The phoenix sizes include the 12.5% repair data.

| Input | Original | phoenix | gzip -9 | xz -9 | Pack | Unpack |
|---|---:|---:|---:|---:|---:|---:|
| English word list (text) | 2.49 MB | 1.07 MB | 0.75 MB | 0.64 MB | 0.06 s | 0.10 s |
| Executables (binary) | 4.00 MB | 2.02 MB | 1.70 MB | 1.16 MB | 0.09 s | 0.19 s |

Recovery on the 4 MB binary archive:

| Damage applied | Result |
|---|---|
| 20,000 random bytes flipped (~1% of the archive) | 19,905 bytes repaired, output identical |
| 512 consecutive bytes destroyed | 512 bytes repaired, output identical |
| 1% scattered plus a 500-byte burst | Refused with exit code 1: beyond capacity, no wrong output |
| 1 byte flipped in the `.gz` of the same data | gzip: `uncompress failed` |

phoenix compresses worse than gzip and xz. That's expected: it trades some ratio for being able to
survive damage, and its entropy coder is a simple single-table (order-0) model.

## Guarantees and limits

**What it guarantees**
- Up to 16 corrupted bytes per 255-byte codeword are corrected, wherever they are.
- Any single burst of up to 512 bytes per 8,160-byte group is corrected.
- The header survives as long as, at each bit position, at least two of its three copies are intact.
- If damage is beyond repair, phoenix exits non-zero and writes nothing. The final CRC-32C check makes it
  very unlikely that a wrong decode is accepted (an undetected error has roughly a 1-in-4-billion chance).

**What it does not handle**
- **Inserted or deleted bytes.** It corrects bytes that were changed, not bytes that were added or removed, because
  removing one byte shifts everything after it. That would need resynchronisation markers.
- **Large files** are processed in memory, with a 4 GiB input limit. Use it on archives that fit in RAM.
- **Small files** have a fixed overhead: output is padded to whole 8 KB groups, so an empty file becomes 8,208 bytes.
- **Encryption.** It protects against accidents, not attackers. Encrypt separately if you need secrecy.

## File format

All integers are little-endian.

```
file     = header ×3 (16 B each), group*
header   = "PHX1" | payload_len u64 | crc32c(previous 12 B) u32
group    = 32 RS(255,223) codewords, byte-interleaved: byte i of codeword j at offset i·32 + j
           (the payload is split into 223-byte blocks; the last group is zero-padded)

payload  = "PHXP" | method u8 | orig_len u64 | crc32c(original) u32 | lz_len u64 | body_len u64 | body
method   = 0: body is the original bytes (used when compression doesn't help)
           1: body = rANS(LZ77(original))
rANS     = 256 × u16 symbol frequencies (sum 4096) | 32-bit final state | renormalisation bytes
LZ77     = sequences of: token (hi nibble literal count, lo nibble match length − 4; 15 = more follows)
           | extra length bytes (255, 255, …, rest) | literals | offset u16 | extra match length bytes
           The last sequence has literals only.
```

## Development

```
src/
  phoenix.h     public interface for all modules
  gf256.c       GF(2^8) arithmetic
  rs.c          Reed-Solomon encoder and decoder
  crc32c.c      checksum
  lz.c          LZ77 compressor and decompressor
  rans.c        rANS entropy coder
  container.c   file format, interleaving, header vote
  main.c        command-line interface and self-test
tests/run.sh    end-to-end damage and recovery tests
```

`make test` runs:
- **`selftest`** under AddressSanitizer and UndefinedBehaviorSanitizer. It checks the field axioms (α generates
  every nonzero element, inverses, associativity, distributivity), the CRC-32C reference value, 5,000 random RS
  trials with 0 to 16 errors each, LZ and rANS round-trips on edge-case sizes, and full archive recovery from
  512-byte bursts in every group plus a destroyed header copy.
- **`tests/run.sh`**: packs text, 1 MB of random data and an empty file, damages each archive, checks
  byte-exact recovery and repair, and checks that heavy damage is refused.

CI runs the same suite on Linux and macOS with both gcc and clang.

**Debugging notes.** Bugs in this kind of code hide well. A mistake in Forney or Chien may show up only at certain
error counts, and an rANS bug usually surfaces as a CRC failure far downstream. Work one layer at a time:
`phoenix selftest` isolates each module, `make asan` catches memory errors in the LZ copy loop and in rANS
renormalisation, and `phoenix corrupt … <seed>` reproduces an exact damage pattern.

## License

[MIT](LICENSE)
