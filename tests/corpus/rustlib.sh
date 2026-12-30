# Sourced by the corpus oracles: the Rust ports (tests/corpus/rust), built
# once into $CORPUS_RUST_TARGET (default ~/.cache/gx-corpus-rust, outside the
# tree; cargo rebuilds only what changed). Sets rustbin to the directory of
# the programs, or to nothing without cargo, saying so.
if command -v cargo > /dev/null; then
	rusttarget=${CORPUS_RUST_TARGET:-${XDG_CACHE_HOME:-$HOME/.cache}/gx-corpus-rust}
	CARGO_TARGET_DIR=$rusttarget cargo build --release --quiet --locked \
		--manifest-path tests/corpus/rust/Cargo.toml || { echo "FAIL: corpus: cargo build" >&2; exit 1; }
	rustbin=$rusttarget/release
else
	rustbin=
	sh tests/skip.sh cargo "the Rust ports are not built or compared (no cargo)" || exit 1
fi
