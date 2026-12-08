#include "engine.h"
#include <slang/ast/Compilation.h>
#include <slang/ast/symbols/CompilationUnitSymbols.h>
#include <slang/ast/symbols/InstanceSymbols.h>
#include <slang/ast/symbols/PortSymbols.h>
#include <slang/ast/types/AllTypes.h>
#include <slang/diagnostics/DiagnosticEngine.h>
#include <slang/syntax/SyntaxTree.h>

namespace gc {
using namespace slang;
using namespace slang::ast;
Interface elaborate(QStringList files, QString selected) {
  CompilationOptions config;
  auto name = selected.toStdString();
  if (!name.empty())
    config.topModules.emplace(name);
  Compilation compilation{Bag{config}};
  for (const auto &file : files) {
    auto loaded = syntax::SyntaxTree::fromFile(file.toStdString());
    if (!loaded)
      throw Error("Cannot read RTL: " + file);
    auto tree = *loaded;
    for (auto &diag : tree->diagnostics())
      if (diag.isError())
        throw Error(
            "RTL syntax error: " +
            QString::fromStdString(DiagnosticEngine(tree->sourceManager()).formatMessage(diag)));
    compilation.addSyntaxTree(tree);
  }
  auto tops = compilation.getRoot().topInstances;
  if (tops.empty())
    throw Error("No elaborated top module: " + selected);
  auto &inst = *tops.front();
  Interface result;
  result.module = QString::fromStdString(std::string(inst.name));
  for (auto symbol : inst.body.getPortList()) {
    auto port = symbol->as_if<PortSymbol>();
    if (!port)
      throw Error("Unsupported composite port");
    QString base = QString::fromStdString(std::string(port->name));
    QString dir;
    switch (port->direction) {
    case ArgumentDirection::In:
      dir = "input";
      break;
    case ArgumentDirection::Out:
      dir = "output";
      break;
    case ArgumentDirection::InOut:
      dir = "inout";
      break;
    default:
      throw Error("Unsupported direction of " + base);
    }
    auto &type = port->getType().getCanonicalType();
    result.ports++;
    if (type.isScalar())
      result.pins.append({base, base, dir});
    else if (auto arr = type.as_if<PackedArrayType>();
             arr && arr->elementType.getCanonicalType().isScalar()) {
      auto range = arr->range;
      for (int bit = range.left;; bit += range.left > range.right ? -1 : 1) {
        result.pins.append({base + "[" + QString::number(bit) + "]", base, dir});
        if (bit == range.right)
          break;
      }
    } else
      throw Error("Cannot bit-blast port " + base +
                  ": unresolved or unsupported array or composite type");
  }
  if (!result.ports)
    throw Error("No ports on " + result.module);
  return result;
}
} // namespace gc
