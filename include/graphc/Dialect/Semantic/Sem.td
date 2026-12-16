include "mlir/IR/OpBase.td"

def Sem_Dialect : Dialect {
  let name = "sem";
  let cppNamespace = "::graphc::sem";
  let summary = "GraphC verification and execution boundaries";
}

def Sem_GuardOp : Op<Sem_Dialect, "guard"> {
  let summary = "Require a predicate at this graph node or report a runtime failure";
  let description = [{
    A failing guard terminates evaluation with the stated reason and stable
    node identity. The optional site is a one-based source expression number.
    Zero denotes a function-level guard. Guards are observable and cannot be
    speculated or removed.
  }];
  let arguments = (ins I1:$condition, StrAttr:$reason, StrAttr:$node,
                       DefaultValuedAttr<I64Attr, "0">:$site);
  let assemblyFormat = "$condition $reason $node attr-dict";
  let hasVerifier = 1;
}
