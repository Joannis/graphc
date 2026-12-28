"""Count content tokens in a fixture trace, without loading model weights."""
import argparse
import hashlib
import json
from pathlib import Path

from tokenizers import Tokenizer


def count(tokenizer, row):
    # Count each message independently. Replay prefix for every assistant turn
    # to show a hypothetical stateless client, excluding trailing observations.
    totals = dict(system=0, user=0, assistant=0, tool=0)
    prefix = replay = turns = 0
    for message in row["messages"]:
        role = message["role"]
        size = len(tokenizer.encode(message["content"], add_special_tokens=False).ids)
        if role == "assistant":
            replay += prefix
            turns += 1
        totals[role] += size
        prefix += size
    if not turns:
        raise ValueError("missing scripted action")
    return dict(project=row["project"], arm=row["arm"], **totals,
                stateless_prompt=replay, turns=turns)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("trace", type=Path)
    parser.add_argument("--tokenizer", type=Path, default=Path("build/tokenizer.json"))
    args = parser.parse_args()
    data = args.tokenizer.read_bytes()
    if hashlib.sha256(data).hexdigest() != "623c34567aebb18582765289fbe23d901c62704d6518d71866e0e58db892b5b7":
        parser.error("expected NVIDIA BF16 tokenizer at d6a003a")
    tokenizer = Tokenizer.from_str(data.decode())
    for line in args.trace.read_text().splitlines():
        print(json.dumps(count(tokenizer, json.loads(line))))
