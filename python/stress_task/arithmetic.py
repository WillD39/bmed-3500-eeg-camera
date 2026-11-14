"""
arithmetic.py - makes the mental-arithmetic questions for the stress task.

Every question is a short expression whose answer is ONE digit (0 - 9), so the
participant answers with a single key press or button click. Examples:
    7 + 2          (level 1)
    6 × 4 ÷ 8      (level 2)
    18 ÷ 3 − 4 + 5 (level 3)

The usual order of operations applies: × and ÷ before + and −.
Divisions always come out exact, and no step ever goes below zero.

Difficulty levels:
    1 = two numbers (1 - 9), + and − only
    2 = two or three numbers (up to 12), + − × ÷
    3 = three or four numbers (up to 20), + − × ÷
× and ÷ always use a number from 2 to 9, so there is never a "× 1" or "÷ 0".
"""

from __future__ import annotations

import random
from dataclasses import dataclass

# How each level builds its questions:
#   (smallest count of numbers, largest count, largest number, operators allowed)
LEVELS = {
    1: (2, 2, 9, "+-"),
    2: (2, 3, 12, "+-*/"),
    3: (3, 4, 20, "+-*/"),
}

# How the operators are shown on screen (proper math symbols)
SYMBOLS = {"+": "+", "-": "−", "*": "×", "/": "÷"}


@dataclass
class Question:
    text: str      # what is shown, e.g. "6 × 4 ÷ 8"
    answer: int    # the correct digit, 0 - 9
    level: int     # the difficulty level it was made with

    @property
    def ascii(self) -> str:
        """The same question with plain keyboard symbols, e.g. "6 * 4 / 8".
        Used in the log files, so they open correctly in any program (Excel too)."""
        return self.text.replace(SYMBOLS["*"], "*").replace(SYMBOLS["/"], "/").replace(SYMBOLS["-"], "-")


def evaluate(numbers: list[int], operators: list[str]) -> int | None:
    """Works out the answer with × and ÷ first, then + and − from left to right.
    Returns None if a division isn't exact, or if any step goes below zero."""
    # Step 1: do every × and ÷, joining those numbers into one value
    values = [numbers[0]]
    plus_minus = []  # the + and − operators that are left for step 2
    for op, n in zip(operators, numbers[1:]):
        if op == "*":
            values[-1] *= n
        elif op == "/":
            if n == 0 or values[-1] % n != 0:
                return None  # not exact
            values[-1] //= n
        else:
            values.append(n)
            plus_minus.append(op)
    # Step 2: + and − from left to right
    total = values[0]
    for op, v in zip(plus_minus, values[1:]):
        total = total + v if op == "+" else total - v
        if total < 0:
            return None  # keep every step positive (fair, and quicker to do in your head)
    return total


def make_question(level: int = 2, rng: random.Random | None = None) -> Question:
    """Makes one random question at the given level (1, 2 or 3) whose answer is 0 - 9.
    It simply tries random expressions until one works (usually within a few tries)."""
    rng = rng or random
    min_count, max_count, biggest, operators_allowed = LEVELS[level]
    for _ in range(100000):
        count = rng.randint(min_count, max_count)
        operators = [rng.choice(operators_allowed) for _ in range(count - 1)]
        numbers = [rng.randint(1, biggest) for _ in range(count)]
        # Keep × and ÷ manageable: multiply/divide by 2 - 9 only
        for i, op in enumerate(operators):
            if op in "*/":
                numbers[i + 1] = rng.randint(2, 9)
        answer = evaluate(numbers, operators)
        if answer is None or not 0 <= answer <= 9:
            continue
        parts = [str(numbers[0])]
        for op, n in zip(operators, numbers[1:]):
            parts += [SYMBOLS[op], str(n)]
        return Question(text=" ".join(parts), answer=answer, level=level)
    raise RuntimeError("Could not make a question - check the LEVELS settings")


if __name__ == "__main__":
    # Run this file on its own to see some examples:  python arithmetic.py
    for level in (1, 2, 3):
        print(f"Level {level}:")
        for _ in range(5):
            q = make_question(level)
            print(f"   {q.text} = {q.answer}")
