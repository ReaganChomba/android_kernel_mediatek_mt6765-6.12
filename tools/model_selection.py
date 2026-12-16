"""Source-level fixture for pinned MGK list/dict selection; not a kernel build.

Evaluates trusted pinned data tables using Python's matching list/dict operations.
This does not replace real Starlark/Bazel validation or certify driver ownership.
"""
import ast
import copy


def evaluate(ack_source, module_source, tables_source, tolerate_missing=False):
    issues, previous = [], {}

    def mutate(obj, key, operation, line, owner):
        absent = key not in obj
        token = (id(obj), key)
        if absent and tolerate_missing:
            issues.append({"line": line, "collection": owner, "operation": operation,
                           "key": key, "previous_removal_line": previous.get(token),
                           "reason": "cleanup targets an entry already absent at this point"})
            return None
        result = obj.pop(key) if operation == "pop" else obj.remove(key)
        previous[token] = line
        return result

    class Instrument(ast.NodeTransformer):
        def visit_Call(self, node):
            self.generic_visit(node)
            if isinstance(node.func, ast.Attribute) and node.func.attr in {"pop", "remove"} and len(node.args) == 1:
                return ast.copy_location(ast.Call(
                    func=ast.Name(id="_record_mutation", ctx=ast.Load()),
                    args=[node.func.value, node.args[0], ast.Constant(node.func.attr),
                          ast.Constant(node.lineno), ast.Constant(ast.unparse(node.func.value))],
                    keywords=[]), node)
            return node

    def fail(message):
        raise RuntimeError(message)

    namespace = {"load": lambda *args, **kwargs: None,
                 "DEFCONFIG_OVERLAYS": "mt6765_overlay.config x652.config",
                 "kernel_version": "6.12", "fail": fail,
                 "_record_mutation": mutate}
    for index, source in enumerate([ack_source, module_source, tables_source]):
        tree = ast.parse(source)
        if any(isinstance(node, (ast.Import, ast.ImportFrom)) for node in ast.walk(tree)):
            raise ValueError("This fixture accepts data-table source, not Python imports")
        tree = Instrument().visit(tree)
        ast.fix_missing_locations(tree)
        exec(compile(tree, "pinned-data-table-" + str(index), "exec"), namespace)
    exports = {key: copy.deepcopy(value) for key, value in namespace.items()
               if key.startswith("mgk_64_") and isinstance(value, (list, dict))}
    return issues, exports
