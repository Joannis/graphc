"""A bounded GraphC escape-time kernel and TV canvas template."""

ITERATIONS = 72
TILE = 32


def literal(value):
    return ["literal", "f64", value]


def fractal(template):
    title = template.get("title", "Fractal field")
    initial = template.get("initial", "mandelbrot")
    if initial not in ("mandelbrot", "julia"):
        raise ValueError("Choose mandelbrot or julia for the initial fractal.")

    state = ["local", 0]
    x = ["field", state, "x"]
    y = ["field", state, "y"]
    count = ["field", state, "count"]
    x2, y2 = ["mul", x, x], ["mul", y, y]
    seed = ["record", {"x": ["arg", 0], "y": ["arg", 1], "count": 0}]
    step = ["if", ["gt", ["add", x2, y2], literal(4.0)], state, ["record", {
        "x": ["add", ["sub", x2, y2], ["arg", 2]],
        "y": ["add", ["mul", literal(2.0), ["mul", x, y]], ["arg", 3]],
        "count": ["add", count, 1],
    }]]
    escape = {
        "interface": {"params": ["f64"] * 4, "result": "i64"},
        "effects": [],
        "body": ["field", ["fold", ITERATIONS, ITERATIONS, seed, step], "count"],
    }

    # mode, first x, y, pixel step, Julia real and imaginary coefficients.
    pixel = ["add", ["arg", 1], ["mul", ["arg", 3], ["cast", "f64", ["local", 1]]]]
    value = ["if", ["arg", 0],
             ["call", "$escape", pixel, ["arg", 2], ["arg", 4], ["arg", 5]],
             ["call", "$escape", literal(0.0), literal(0.0), pixel, ["arg", 2]]]
    body = ["fold", TILE, TILE, ["array", *([0] * TILE)],
            ["put", ["local", 0], ["local", 1], value]]
    return {
        "title": title, "initial": initial,
        "params": ["bool", *(["f64"] * 5)],
        "result": {"array": "i64", "length": TILE},
        "helper": escape,
        "body": body,
        "cases": [
            {"args": [False, 0, 0, 0, 0, 0], "expected": [ITERATIONS] * TILE},
            {"args": [False, -1, 0, 0, 0, 0], "expected": [ITERATIONS] * TILE},
            {"args": [False, 2, 0, 0, 0, 0], "expected": [2] * TILE},
            {"args": [False, 3, 0, 0, 0, 0], "expected": [1] * TILE},
            {"args": [False, 0, 0, 1, 0, 0], "expected": [ITERATIONS, 3, 2] + [1] * (TILE - 3)},
            {"args": [True, 0, 0, 1, 0, 0], "expected": [ITERATIONS, ITERATIONS, 1] + [0] * (TILE - 3)},
        ],
    }
