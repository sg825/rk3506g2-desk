"""Convert the built-in control phrases using a caller-provided model lexicon."""

import argparse
from pathlib import Path

zh = [
    ("切歌", "qiē gē", "NEXT"),
    ("下一首", "xià yī shǒu", "NEXT"),
    ("换一首", "huàn yī shǒu", "NEXT"),
    ("上一首", "shàng yī shǒu", "PREVIOUS"),
    ("播放音乐", "bō fàng yīn yuè", "PLAY"),
    ("继续播放", "jì xù bō fàng", "PLAY"),
    ("暂停音乐", "zàn tíng yīn yuè", "PAUSE"),
    ("停止播放", "tíng zhǐ bō fàng", "PAUSE"),
    ("音量大一点", "yīn liàng dà yī diǎn", "VOLUME_UP"),
    ("音量小一点", "yīn liàng xiǎo yī diǎn", "VOLUME_DOWN"),
]
en = [
    ("NEXT SONG", "NEXT"),
    ("NEXT TRACK", "NEXT"),
    ("PREVIOUS SONG", "PREVIOUS"),
    ("PREVIOUS TRACK", "PREVIOUS"),
    ("PLAY MUSIC", "PLAY"),
    ("RESUME MUSIC", "PLAY"),
    ("PAUSE MUSIC", "PAUSE"),
    ("STOP MUSIC", "PAUSE"),
    ("VOLUME UP", "VOLUME_UP"),
    ("VOLUME DOWN", "VOLUME_DOWN"),
]
initials = (
    "zh",
    "ch",
    "sh",
    "b",
    "p",
    "m",
    "f",
    "d",
    "t",
    "n",
    "l",
    "g",
    "k",
    "h",
    "j",
    "q",
    "x",
    "r",
    "z",
    "c",
    "s",
    "y",
    "w",
)


def ppinyin(s):
    for initial in initials:
        if s.startswith(initial) and len(s) > len(initial):
            return [initial, s[len(initial) :]]
    return [s]


def generate(tokens, english):
    vocab = {
        line.rsplit(maxsplit=1)[0]
        for line in tokens.read_text(encoding="utf8").splitlines()
        if line.strip()
    }
    lexicon = {}
    for line in english.read_text(encoding="utf8").splitlines():
        fields = line.split()
        if len(fields) > 1:
            lexicon.setdefault(fields[0].upper(), fields[1:])
    rows = []

    def encode(phones, intent, tuning=""):
        if not phones or any(token not in vocab for token in phones):
            raise ValueError(f"Unsupported model vocabulary for {intent}")
        rows.append(" ".join(phones) + tuning + f" @{intent}")

    for phrase, pinyin, intent in zh:
        phones = [token for syllable in pinyin.split() for token in ppinyin(syllable)]
        encode(phones, intent, " :3.5 #0.10" if phrase == "切歌" else "")
    for phrase, intent in en:
        try:
            phones = [phone for word in phrase.split() for phone in lexicon[word]]
        except KeyError as error:
            raise ValueError(
                f"English pronunciation missing for {error.args[0]}"
            ) from None
        encode(phones, intent)
    return rows


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--tokens", type=Path, required=True)
    parser.add_argument("--lexicon", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    rows = generate(args.tokens, args.lexicon)
    with args.output.open("x", encoding="utf8", newline="\n") as out:
        out.write("\n".join(rows) + "\n")
    print(f"Wrote {len(rows)} phrases")


if __name__ == "__main__":
    main()
