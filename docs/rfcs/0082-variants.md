# 0082 — Algebraic variants and bounded recursive values

A variant is a structural sum of named products. Each case lists zero or
more named fields. The following type admits a leaf or a pair of trees.

```json
{"variant":{"leaf":{"n":"i64"},"pair":{"left":"self","right":"self"}},"capacity":7}
```

A host value has one case key and exactly its declared fields. For example
`{"pair":{"left":{"leaf":{"n":2}},"right":{"leaf":{"n":3}}}}`.
The empty product is `{}`. Constructors evaluate fields in label order.
The type checker accepts ordinary inline field types, including other
variants and shared layouts. A direct `self` field denotes a complete
immutable value of this same type. Each recursive descriptor needs a base
case and an explicit node capacity large enough for each constructor with
leaf children. Other layouts omit capacity. The existing cycle check still
rejects references that would require infinite by-value layouts.

## Expressions

* `["variant",type,case,fields]` checks every field, including recursive
  children. A tree too large to construct fails with `capacity`.
* `["is_case",value,case]` tests a discriminant. A wrong-case
  `["case_field",value,case,field]` fails with `variant`.
* `["match",value,{"variant":"t"},arms]` binds the scrutinee once.
  A branch uses `["payload","t","left"]` to select the left field of
  its case. A raw `["ref","t"]` still names the entire value. Every
  arm must have the same result type.

The flow expander emits one `case_index` carrying the sorted arm names,
followed by balanced conditional dispatch. The typed checker compares
these names with the resolved layout, even for one arm. It checks every
projection. The coverage witness survives expansion and changes to a
referenced type invalidate consumers through existing layout reads.
Tests and contracts can use the canonical operations directly.

## Layout and proof

Case order and field order are lexicographic. An ordinary value occupies
one row containing its zero-based tag and all nonrecursive fields of all
cases. A recursive row adds a subtree span in nodes after the tag. Child
subtrees immediately follow a parent in field order, in preorder. Inactive
fields and unused rows are zero. The capacity times row width must fit
the existing 64-word limit. No frame or descriptor transports a pointer.
The generated C type has a `tag` and active `as_CASE.f_FIELD` members.
Recursive C values use `nodes[i]` with a `span` on each active row.

Construction concatenates complete subtrees with checked total size.
Projection skips earlier siblings and clears the suffix. Lowering uses
fixed-index shifts with one stage per bit of capacity. The checker
charges for this work. The native adapter accepts arbitrary JSON field
order and emits canonical frames. It checks subtree spans on return.
The C header validates the active input, including every subtree extent.

Symbolic inputs enforce the row domain and zero padding. Starting just
after each active parent, advance by the positive span of each active
child, checking against the root length before every advance. The final
cursor must equal that parent's end. Thus every subtree is contiguous
and each edge descends to a strictly later row. The symbolic operations
preserve the layout and the guard ordering. An inconclusive solver run
supplies no proof. Recursive program verification still requires the
existing supported proof rules. Sampling generates finite trees within
the same budget.

## Compatibility

This is GraphC semantics 18. Package artifacts record the minimum
semantics of the types and operations used. The existing frame ABI
already carries typed inline words. Type, MLIR, test and contract
query versions change, with the variant translation included in the
symbolic implementation stamp. No database migration or worker wire
change is required. See [the integration test](../../tests/Integration/variants.py).
