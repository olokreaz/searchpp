#include "semgraph/indexer.hpp"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <clang/AST/RecursiveASTVisitor.h>
#include <clang/Frontend/ASTUnit.h>
#include <clang/Frontend/CompilerInstance.h>
#include <clang/Frontend/FrontendAction.h>
#include <clang/Frontend/MultiplexConsumer.h>
#include <clang/Frontend/TextDiagnosticPrinter.h>
#include <clang/Index/IndexDataConsumer.h>
#include <clang/Index/IndexingAction.h>
#include <clang/Index/IndexingOptions.h>
#include <clang/Lex/Lexer.h>
#include <clang/Tooling/JSONCompilationDatabase.h>
#include <clang/Tooling/Tooling.h>
#include <clang/UnifiedSymbolResolution/USRGeneration.h>
#include <filesystem>
#include <llvm/Support/JSON.h>
#include <mutex>
#include <stdexcept>
#include <sys/resource.h>
#include <thread>
#include <unordered_map>
#include <unordered_set>
namespace semgraph {
namespace {
using namespace clang;
using namespace clang::index;
namespace fs = std::filesystem;
bool has(SymbolRoleSet roles, SymbolRole role) {
  return roles & static_cast<unsigned>(role);
}
class Diagnostics : public TextDiagnosticPrinter {
public:
  using TextDiagnosticPrinter::TextDiagnosticPrinter;
  bool failed{};
  void HandleDiagnostic(DiagnosticsEngine::Level level, const Diagnostic &info) override {
    if (level >= DiagnosticsEngine::Error)
      failed = true;
    TextDiagnosticPrinter::HandleDiagnostic(level, info);
  }
};
std::string path(llvm::StringRef p, const std::string &cwd) {
  if (p.empty() || p.starts_with("<"))
    return {};
  std::error_code ec;
  auto result = fs::weakly_canonical(fs::path(cwd) / p.str(), ec);
  return ec ? (fs::path(cwd) / p.str()).lexically_normal().string() : result.string();
}
class Collector : public IndexDataConsumer {
  Unit &unit;
  std::string cwd;
  ASTContext *ctx{};
  std::unordered_map<const Decl *, std::string> ids;
  std::unordered_set<std::string> deps;
  std::unordered_set<std::string> files;
  std::unordered_map<std::string, std::string> paths;
  std::unordered_set<const Decl *> recorded;
  std::unordered_set<std::string> types;
  std::unordered_set<std::string> flowNodes;
  const std::string &absolute(llvm::StringRef name) {
    auto key = name.str();
    auto it = paths.find(key);
    if (it == paths.end())
      it = paths.emplace(key, path(name, cwd)).first;
    return it->second;
  }

public:
  Collector(Unit &u, std::string dir) : unit(u), cwd(std::move(dir)) {}
  void initialize(ASTContext &c) override {
    ctx = &c;
  }
  Position pos(SourceLocation loc) {
    auto &sm = ctx->getSourceManager();
    loc = sm.getExpansionLoc(loc);
    if (loc.isInvalid())
      return {};
    return {absolute(sm.getFilename(loc)), static_cast<int>(sm.getSpellingLineNumber(loc)),
            static_cast<int>(sm.getSpellingColumnNumber(loc))};
  }
  std::string file(const std::string &p) {
    if (p.empty())
      return {};
    auto id = "file:" + p;
    if (files.insert(p).second)
      unit.symbols.push_back({id, p, "file", "", {p, 1, 1}, true});
    return id;
  }
  std::string id(const Decl *d) {
    if (!d || isa<TranslationUnitDecl>(d))
      return {};
    if (auto *param = dyn_cast<ParmVarDecl>(d))
      if (auto *function = dyn_cast<FunctionDecl>(param->getDeclContext()))
        return id(function) + ":param:" + std::to_string(param->getFunctionScopeIndex());
    d = d->getCanonicalDecl();
    if (auto it = ids.find(d); it != ids.end())
      return it->second;
    llvm::SmallString<128> usr;
    if (generateUSRForDecl(d, usr))
      return {};
    std::string key = usr.str().str();
    if (usr.starts_with("c:") && !usr.starts_with("c:@"))
      key = pos(d->getBeginLoc()).file + ":" + key;
    auto *named = dyn_cast<NamedDecl>(d);
    auto *ns = dyn_cast<NamespaceDecl>(d);
    auto *parent = d->getParentFunctionOrMethod();
    auto *parentFunction =
        parent ? dyn_cast<FunctionDecl>(Decl::castFromDeclContext(parent)) : nullptr;
    if (d->isInAnonymousNamespace() || (ns && ns->isAnonymousNamespace()) ||
        (named && named->getFormalLinkage() == Linkage::Internal) ||
        (parentFunction && parentFunction->getFormalLinkage() == Linkage::Internal))
      key = "tu:" + unit.id + ":" + key;
    return ids.emplace(d, std::move(key)).first->second;
  }
  std::string symbol(const Decl *d, SourceLocation loc = {}, bool def = false) {
    auto key = id(d);
    if (key.empty())
      return {};
    auto p = pos(loc.isValid() ? loc : d->getLocation());
    if (p.file.empty())
      return {};
    if (!loc.isValid() && !recorded.insert(d).second)
      return key;
    auto *named = dyn_cast<NamedDecl>(d);
    std::string name = named ? named->getQualifiedNameAsString() : d->getDeclKindName();
    std::string type;
    if (auto *value = dyn_cast<ValueDecl>(d))
      type = value->getType().getAsString();
    if (auto *ft = dyn_cast<FunctionTemplateDecl>(d))
      type = ft->getTemplatedDecl()->getType().getAsString();
    auto info = getSymbolInfo(d);
    auto kind = getSymbolKindString(info.Kind).str();
    if (info.Properties &
        static_cast<SymbolPropertySet>(SymbolProperty::TemplatePartialSpecialization))
      kind += "-partial-specialization";
    else if (info.Properties &
             static_cast<SymbolPropertySet>(SymbolProperty::TemplateSpecialization))
      kind += "-specialization";
    else if (isa<TemplateDecl>(d) ||
             (info.Properties & static_cast<SymbolPropertySet>(SymbolProperty::Generic)))
      kind += "-template";
    unit.symbols.push_back({key, name, kind, type, p, def});
    return key;
  }
  void edge(std::string from, std::string to, RelationKind kind, Position p, std::string type = {},
            std::string args = {}, bool potential = false, std::string context = {}) {
    if (from.empty() || to.empty() || p.file.empty())
      return;
    if (context.empty())
      context = from;
    unit.edges.push_back({from, to, std::string(relationName(kind)), std::move(p),
                          std::move(context), std::move(type), std::move(args), potential});
  }
  std::string owner(const Decl *d, const Position &p) {
    auto s = symbol(d);
    return s.empty() ? file(p.file) : s;
  }
  std::string unknownTarget(const Position &p, const std::string &type) {
    auto key = "indirect:" + p.file + ":" + std::to_string(p.line) + ":" + std::to_string(p.column);
    unit.symbols.push_back({key, "<indirect call>", "indirect-call-target", type, p, false});
    return key;
  }
  bool system(SourceLocation loc) const {
    return loc.isValid() &&
           ctx->getSourceManager().isInSystemHeader(ctx->getSourceManager().getExpansionLoc(loc));
  }
  const LangOptions &lang() const {
    return ctx->getLangOpts();
  }
  std::string expressionText(const Expr *expr) {
    auto text = Lexer::getSourceText(CharSourceRange::getTokenRange(expr->getSourceRange()),
                                     ctx->getSourceManager(), ctx->getLangOpts());
    return text.empty() ? expr->getStmtClassName() : llvm::json::fixUTF8(text);
  }
  std::string flowNode(const Decl *context, const Expr *expr, std::string kind, std::string name) {
    auto p = pos(expr->getExprLoc());
    if (p.file.empty())
      return {};
    auto end = pos(expr->getEndLoc());
    auto source = owner(context, p);
    auto type = expr->getType().getAsString();
    auto key =
        "flow:" + digestBytes(source + "|" + p.file + "|" + std::to_string(p.line) + ":" +
                              std::to_string(p.column) + "|" + std::to_string(end.line) + ":" +
                              std::to_string(end.column) + "|" + kind + "|" + type + "|" + name);
    if (flowNodes.insert(key).second) {
      unit.symbols.push_back({key, std::move(name), std::move(kind), std::move(type), p, false});
      edge(source, key, RelationKind::Contains, p);
    }
    return key;
  }
  std::string returnSlot(const FunctionDecl *function) {
    if (!function || function->getReturnType()->isVoidType())
      return {};
    auto ownerId = symbol(function);
    if (ownerId.empty())
      return {};
    auto p = pos(function->getLocation());
    auto key = "return:" + ownerId;
    if (flowNodes.insert(key).second) {
      unit.symbols.push_back({key, function->getQualifiedNameAsString() + "::return", "flow-return",
                              function->getReturnType().getAsString(), p, false});
      edge(ownerId, key, RelationKind::Contains, p);
    }
    return key;
  }
  template <class Call> std::string arguments(const Call *call, unsigned offset = 0) {
    llvm::json::Array list;
    for (unsigned i = offset; i < call->getNumArgs(); ++i) {
      auto *a = call->getArg(i);
      auto text = Lexer::getSourceText(CharSourceRange::getTokenRange(a->getSourceRange()),
                                       ctx->getSourceManager(), ctx->getLangOpts());
      llvm::json::Object obj{{"text", llvm::json::fixUTF8(text)},
                             {"type", a->getType().getAsString()}};
      Expr::EvalResult result;
      if (auto *literal = dyn_cast<StringLiteral>(a->IgnoreParenImpCasts());
          literal && (literal->isOrdinary() || literal->isUTF8())) {
        obj["value"] = llvm::json::fixUTF8(literal->getBytes());
      } else if (!a->isValueDependent() && !a->isTypeDependent() &&
                 a->EvaluateAsRValue(result, *ctx)) {
        llvm::SmallString<32> v;
        if (result.Val.isInt()) {
          result.Val.getInt().toString(v, 10);
          obj["value"] = v.str().str();
        } else if (result.Val.isFloat()) {
          result.Val.getFloat().toString(v);
          obj["value"] = v.str().str();
        }
      }
      list.push_back(std::move(obj));
    }
    return llvm::formatv("{0}", llvm::json::Value(std::move(list))).str();
  }
  bool handleDeclOccurrence(const Decl *d, SymbolRoleSet roles,
                            llvm::ArrayRef<SymbolRelation> relations, SourceLocation loc,
                            ASTNodeInfo node) override {
    auto &sm = ctx->getSourceManager();
    if (sm.isInSystemHeader(sm.getExpansionLoc(loc)))
      return true;
    auto p = pos(loc);
    if (p.file.empty())
      return true;
    bool declaration = has(roles, SymbolRole::Declaration) || has(roles, SymbolRole::Definition);
    auto target =
        symbol(d, declaration ? loc : SourceLocation{}, has(roles, SymbolRole::Definition));
    if (target.empty())
      return true;
    auto from = owner(node.Parent, p);
    if (declaration) {
      auto parent = owner(Decl::castFromDeclContext(d->getDeclContext()), p);
      if (parent != target)
        edge(parent, target, RelationKind::Contains, p);
    }
    if (has(roles, SymbolRole::Reference))
      edge(from, target, RelationKind::References, p);
    if (has(roles, SymbolRole::Read))
      edge(from, target, RelationKind::Reads, p);
    if (has(roles, SymbolRole::Write))
      edge(from, target, RelationKind::Writes, p);
    if (has(roles, SymbolRole::Reference) && (isa<TypeDecl>(d) || isa<ClassTemplateDecl>(d)))
      edge(from, target, RelationKind::UsesType, p);
    for (auto &relation : relations) {
      auto other = symbol(relation.RelatedSymbol);
      if (has(relation.Roles, SymbolRole::RelationBaseOf))
        edge(other, target, RelationKind::Inherits, p);
      if (has(relation.Roles, SymbolRole::RelationOverrideOf))
        edge(target, other, RelationKind::Overrides, p);
      if (has(relation.Roles, SymbolRole::RelationSpecializationOf))
        edge(target, other, RelationKind::Instantiates, p);
    }
    return true;
  }
  void typeUse(const Decl *d, QualType type) {
    if (type.isNull())
      return;
    auto p = pos(d->getLocation());
    if (p.file.empty())
      return;
    auto canonical = type.getCanonicalType();
    auto name = canonical.getAsString();
    llvm::SmallString<128> usr;
    std::string key;
    if (!generateUSRForType(canonical, *ctx, usr))
      key = "type:" + usr.str().str();
    else
      key = "type:" + name;
    if (types.insert(key).second)
      unit.symbols.push_back({key, name, "type", name, {}, false});
    edge(symbol(d), key, RelationKind::UsesType, p, name);
  }
  bool handleMacroOccurrence(const IdentifierInfo *name, const MacroInfo *mi, SymbolRoleSet roles,
                             SourceLocation loc) override {
    if (!mi || !ctx || ctx->getSourceManager().isInSystemHeader(loc))
      return true;
    auto p = pos(loc), definition = pos(mi->getDefinitionLoc());
    if (p.file.empty() || definition.file.empty())
      return true;
    llvm::SmallString<128> usr;
    if (generateUSRForMacro(name->getName(), mi->getDefinitionLoc(), ctx->getSourceManager(), usr))
      return true;
    auto key = "macro:" + definition.file + ":" + usr.str().str();
    unit.symbols.push_back({key, name->getName().str(), "macro", "", definition, true});
    if (has(roles, SymbolRole::Definition))
      edge(file(p.file), key, RelationKind::Contains, p);
    else
      edge(file(p.file), key, RelationKind::References, p);
    return true;
  }
  void include(SourceLocation loc, llvm::StringRef name) {
    if (ctx->getSourceManager().isInSystemHeader(loc))
      return;
    auto p = pos(loc);
    auto to = file(absolute(name));
    edge(file(p.file), to, RelationKind::Includes, p);
  }
  void finish() override {
    auto &sm = ctx->getSourceManager();
    for (auto i = sm.fileinfo_begin(); i != sm.fileinfo_end(); ++i) {
      auto p = absolute(i->first.getName());
      if (p.empty() || !deps.insert(p).second)
        continue;
      auto buffer = i->second->getBufferDataIfLoaded();
      unit.dependencies.push_back({p, buffer ? digestBytes(*buffer) : digestFile(p)});
    }
    if (deps.insert(unit.file).second)
      unit.dependencies.push_back({unit.file, digestFile(unit.file)});
  }
};
class Includes : public PPCallbacks {
  Collector &collector;

public:
  explicit Includes(Collector &c) : collector(c) {}
  void InclusionDirective(SourceLocation loc, const Token &, llvm::StringRef, bool, CharSourceRange,
                          OptionalFileEntryRef file, llvm::StringRef, llvm::StringRef,
                          const Module *, bool, SrcMgr::CharacteristicKind) override {
    if (file)
      collector.include(loc, file->getName());
  }
};
// A declaration-level may-flow graph, with explicit expression and call-site nodes.
class ValueFlowBuilder {
  Collector &c;
  std::unordered_map<const Expr *, std::string> values;

  std::string node(const Expr *expr, const Decl *context, std::string kind,
                   std::string label = {}) {
    if (label.empty())
      label = c.expressionText(expr);
    return c.flowNode(context, expr, std::move(kind), std::move(label));
  }

  void link(const std::string &from, const std::string &to, const Expr *site, const Decl *context,
            std::string operation, bool potential = false, std::string detail = {},
            std::string callsite = {}, std::string callContext = {}) {
    if (from.empty() || to.empty() || from == to)
      return;
    auto p = c.pos(site->getExprLoc());
    llvm::json::Object metadata{{"operation", std::move(operation)},
                                {"expression", c.expressionText(site)}};
    if (!detail.empty())
      metadata["detail"] = std::move(detail);
    if (!callsite.empty()) {
      metadata["callsite"] = std::move(callsite);
      metadata["call_context"] = std::move(callContext);
    }
    c.edge(from, to, RelationKind::ValueFlow, p, site->getType().getAsString(),
           llvm::formatv("{0}", llvm::json::Value(std::move(metadata))).str(), potential,
           c.owner(context, p));
  }

  std::pair<std::string, std::string> callsite(const Expr *call, const Decl *context) {
    auto p = c.pos(call->getExprLoc());
    auto end = c.pos(call->getEndLoc());
    auto key =
        "call:" + digestBytes(c.owner(context, p) + "|" + p.file + ":" + std::to_string(p.line) +
                              ":" + std::to_string(p.column) + ":" + std::to_string(end.line) +
                              ":" + std::to_string(end.column) + "|" + c.expressionText(call));
    auto *named = dyn_cast_or_null<NamedDecl>(context);
    auto label = (named ? named->getQualifiedNameAsString() : std::string("file scope")) + " @ " +
                 fs::path(p.file).filename().string() + ":" + std::to_string(p.line) + ":" +
                 std::to_string(p.column);
    return {std::move(key), std::move(label)};
  }

  void store(const Expr *lhs, const std::string &source, const Expr *site, const Decl *context) {
    auto *destination = lhs->IgnoreParenImpCasts();
    if (auto *reference = dyn_cast<DeclRefExpr>(destination)) {
      link(source, c.symbol(reference->getDecl()), site, context, "assign");
    } else if (auto *member = dyn_cast<MemberExpr>(destination)) {
      auto receiver = c.expressionText(member->getBase());
      auto write =
          node(destination, context, "flow-field-write", "write " + c.expressionText(destination));
      link(source, write, site, context, "assign", false, receiver);
      link(write, c.symbol(member->getMemberDecl()), site, context, "field-store", true, receiver);
    } else {
      auto write =
          node(destination, context, "flow-memory-write", "write " + c.expressionText(destination));
      link(source, write, site, context, "indirect-store", true);
    }
  }

  std::string expression(const Expr *expr, const Decl *context) {
    if (auto *reference = dyn_cast<DeclRefExpr>(expr))
      return c.symbol(reference->getDecl());
    if (auto *member = dyn_cast<MemberExpr>(expr)) {
      if (!isa<FieldDecl, VarDecl>(member->getMemberDecl()))
        return c.symbol(member->getMemberDecl());
      auto read = node(expr, context, "flow-field-read", "read " + c.expressionText(expr));
      link(c.symbol(member->getMemberDecl()), read, expr, context, "field-load", true,
           c.expressionText(member->getBase()));
      return read;
    }
    if (auto *paren = dyn_cast<ParenExpr>(expr))
      return value(paren->getSubExpr(), context);
    if (auto *cleanups = dyn_cast<ExprWithCleanups>(expr))
      return value(cleanups->getSubExpr(), context);
    if (auto *temporary = dyn_cast<MaterializeTemporaryExpr>(expr))
      return value(temporary->getSubExpr(), context);
    if (auto *temporary = dyn_cast<CXXBindTemporaryExpr>(expr))
      return value(temporary->getSubExpr(), context);
    if (auto *arg = dyn_cast<CXXDefaultArgExpr>(expr))
      return value(arg->getExpr(), context);
    if (auto *init = dyn_cast<CXXDefaultInitExpr>(expr))
      return value(init->getExpr(), context);
    if (auto *cast = dyn_cast<CastExpr>(expr)) {
      auto *operand = cast->getSubExpr();
      auto conversion = cast->getCastKind();
      // Reading a scalar lvalue is represented by its declaration or field-read node.
      if (isa<ImplicitCastExpr>(cast) && (conversion == CK_LValueToRValue || conversion == CK_NoOp))
        return value(operand, context);
      // Clang can represent a written cast as a NoOp wrapping its actual conversion.
      if (!isa<ImplicitCastExpr>(cast) && conversion == CK_NoOp)
        if (auto *implicit = dyn_cast<ImplicitCastExpr>(operand);
            implicit && implicit->getType() == cast->getType() &&
            implicit->getCastKind() != CK_NoOp && implicit->getCastKind() != CK_LValueToRValue) {
          conversion = implicit->getCastKind();
          operand = implicit->getSubExpr();
        }
      auto input = value(operand, context);
      auto output = node(expr, context, "flow-cast",
                         std::string(CastExpr::getCastKindName(conversion)) + " → " +
                             cast->getType().getAsString());
      link(input, output, expr, context, "cast", false, operand->getType().getAsString());
      return output;
    }
    if (auto *binary = dyn_cast<BinaryOperator>(expr)) {
      auto rhs = value(binary->getRHS(), context);
      if (binary->getOpcode() == BO_Comma)
        return rhs;
      if (binary->isAssignmentOp()) {
        auto assigned = rhs;
        if (binary->isCompoundAssignmentOp()) {
          assigned = node(expr, context, "flow-operation");
          link(value(binary->getLHS(), context), assigned, expr, context, "compound-left");
          link(rhs, assigned, expr, context, "compound-right");
        }
        store(binary->getLHS(), assigned, expr, context);
        return assigned;
      }
      auto output = node(expr, context, "flow-operation");
      link(value(binary->getLHS(), context), output, expr, context, "operand-left", false,
           binary->getOpcodeStr().str());
      link(rhs, output, expr, context, "operand-right", false, binary->getOpcodeStr().str());
      return output;
    }
    if (auto *conditional = dyn_cast<ConditionalOperator>(expr)) {
      auto output = node(expr, context, "flow-operation");
      link(value(conditional->getTrueExpr(), context), output, expr, context, "true-branch", true);
      link(value(conditional->getFalseExpr(), context), output, expr, context, "false-branch",
           true);
      return output;
    }
    if (auto *unary = dyn_cast<UnaryOperator>(expr)) {
      if (unary->getOpcode() == UO_AddrOf)
        return node(expr, context, "flow-address");
      if (unary->getOpcode() == UO_Deref)
        return node(expr, context, "flow-memory-read");
      auto output = node(expr, context, "flow-operation");
      auto input = value(unary->getSubExpr(), context);
      link(input, output, expr, context, "unary", false,
           UnaryOperator::getOpcodeStr(unary->getOpcode()).str());
      if (unary->isIncrementDecrementOp()) {
        store(unary->getSubExpr(), output, expr, context);
        if (unary->isPostfix())
          return input;
      }
      return output;
    }
    if (isa<CallExpr>(expr))
      return node(expr, context, "flow-call-result");
    if (isa<CXXConstructExpr, InitListExpr>(expr))
      return node(expr, context, "flow-construction");
    if (isa<IntegerLiteral, FloatingLiteral, CharacterLiteral, CXXBoolLiteralExpr, StringLiteral,
            CXXNullPtrLiteralExpr>(expr))
      return node(expr, context, "flow-constant");
    if (isa<ArraySubscriptExpr>(expr))
      return node(expr, context, "flow-memory-read");
    // Opaque expressions are visible, but their inputs are not guessed.
    return node(expr, context, "flow-expression");
  }

public:
  explicit ValueFlowBuilder(Collector &collector) : c(collector) {}

  std::string value(const Expr *expr, const Decl *context) {
    if (!expr || expr->getType().isNull() || expr->getType()->isVoidType() ||
        c.system(expr->getExprLoc()))
      return {};
    if (auto it = values.find(expr); it != values.end())
      return it->second;
    auto result = expression(expr, context);
    values.emplace(expr, result);
    return result;
  }

  void initialize(const ValueDecl *destination, const Expr *init, const Decl *context) {
    if (!init)
      return;
    auto source = value(init, context);
    link(source, c.symbol(destination), init, context, "initialize", isa<FieldDecl>(destination));
  }

  void returned(const ReturnStmt *statement, const Decl *context) {
    auto *function = dyn_cast_or_null<FunctionDecl>(context);
    if (auto *expr = statement->getRetValue(); function && expr)
      link(value(expr, context), c.returnSlot(function), expr, context, "return");
  }

  template <class Call>
  void arguments(const Call *call, const FunctionDecl *target, const Decl *context,
                 unsigned offset = 0) {
    auto [site, label] = callsite(call, context);
    for (unsigned i = 0; i + offset < call->getNumArgs() && i < target->getNumParams(); ++i) {
      auto *arg = call->getArg(i + offset);
      // Formal parameters summarize all callers; the boundary is a may-flow.
      link(value(arg, context), c.symbol(target->getParamDecl(i)), arg, context, "argument", true,
           std::to_string(i) + " → " + target->getQualifiedNameAsString(), site, label);
    }
  }

  void callResult(const CallExpr *call, const FunctionDecl *target, const Decl *context) {
    if (!call->getType()->isVoidType()) {
      auto [site, label] = callsite(call, context);
      link(c.returnSlot(target), value(call, context), call, context, "call-result", true,
           target->getQualifiedNameAsString(), site, label);
    }
  }
};
class Visitor : public RecursiveASTVisitor<Visitor> {
  Collector &c;
  ValueFlowBuilder flow;
  const Decl *context{};
  std::unordered_map<const Stmt *, const FunctionDecl *> lambdaBodies;
  std::vector<std::pair<const Stmt *, const Decl *>> lambdaContexts;
  template <class Call>
  void passArguments(const Call *call, const FunctionDecl *target, const std::string &from,
                     const Position &p, bool potential, unsigned offset = 0) {
    flow.arguments(call, target, context, offset);
    for (unsigned i = 0; i + offset < call->getNumArgs() && i < target->getNumParams(); ++i) {
      auto *arg = call->getArg(i + offset);
      auto source = from;
      if (auto *ref = dyn_cast<DeclRefExpr>(arg->IgnoreParenImpCasts()))
        source = c.symbol(ref->getDecl());
      c.edge(source, c.symbol(target->getParamDecl(i)), RelationKind::PassesArgument, p,
             arg->getType().getAsString(), std::to_string(i), potential, from);
    }
  }

public:
  explicit Visitor(Collector &collector) : c(collector), flow(collector) {}
  bool shouldVisitTemplateInstantiations() const {
    return true;
  }
  bool VisitLambdaExpr(LambdaExpr *lambda) {
    lambdaBodies.emplace(lambda->getBody(), lambda->getCallOperator());
    return true;
  }
  bool dataTraverseStmtPre(Stmt *statement) {
    if (auto it = lambdaBodies.find(statement); it != lambdaBodies.end()) {
      lambdaContexts.emplace_back(statement, context);
      context = it->second;
    }
    return true;
  }
  bool dataTraverseStmtPost(Stmt *statement) {
    if (!lambdaContexts.empty() && lambdaContexts.back().first == statement) {
      context = lambdaContexts.back().second;
      lambdaContexts.pop_back();
    }
    return true;
  }
  bool TraverseDecl(Decl *d) {
    if (!d)
      return true;
    if (c.system(d->getLocation()))
      return true;
    auto previous = context;
    if (isa<FunctionDecl>(d) || (!context && (isa<VarDecl>(d) || isa<FieldDecl>(d))))
      context = d;
    bool result = RecursiveASTVisitor::TraverseDecl(d);
    context = previous;
    return result;
  }
  bool VisitCallExpr(CallExpr *call) {
    auto p = c.pos(call->getCallee()->getExprLoc());
    if (p.file.empty())
      return true;
    auto from = c.owner(context, p);
    auto *target = call->getDirectCallee();
    std::string dest;
    bool potential = false;
    unsigned argumentOffset = 0;
    if (auto *method = dyn_cast_or_null<CXXMethodDecl>(target))
      if (isa<CXXOperatorCallExpr>(call) && method->isImplicitObjectMemberFunction())
        argumentOffset = 1;
    auto args = c.arguments(call, argumentOffset);
    if (target) {
      if (auto *method = dyn_cast<CXXMethodDecl>(target)) {
        potential = method->isVirtual();
        if (auto *member = dyn_cast<MemberExpr>(call->getCallee()->IgnoreParenImpCasts()))
          if (!member->performsVirtualDispatch(c.lang()))
            potential = false;
        if (potential) {
          const Expr *object = nullptr;
          if (auto *memberCall = dyn_cast<CXXMemberCallExpr>(call))
            object = memberCall->getImplicitObjectArgument();
          else if (argumentOffset && call->getNumArgs())
            object = call->getArg(0);
          if (auto *exact = method->getDevirtualizedMethod(object, c.lang().AppleKext)) {
            target = exact;
            potential = false;
          }
        }
      }
      dest = c.symbol(target);
    } else {
      potential = true;
      if (auto *callee = call->getCalleeDecl()) {
        dest = c.symbol(callee);
        if (auto *var = dyn_cast<VarDecl>(callee); var && var->hasInit()) {
          auto *init = var->getInit()->IgnoreParenCasts();
          if (auto *address = dyn_cast<UnaryOperator>(init);
              address && address->getOpcode() == UO_AddrOf)
            init = address->getSubExpr()->IgnoreParenCasts();
          if (auto *reference = dyn_cast<DeclRefExpr>(init))
            if (auto *candidate = dyn_cast<FunctionDecl>(reference->getDecl())) {
              c.edge(from, c.symbol(candidate), RelationKind::Calls, p,
                     call->getType().getAsString(), args, true);
              passArguments(call, candidate, from, p, true);
              flow.callResult(call, candidate, context);
            }
        }
      }
      if (dest.empty())
        dest = c.unknownTarget(p, call->getCallee()->getType().getAsString());
    }
    c.edge(from, dest, RelationKind::Calls, p, call->getType().getAsString(), args, potential);
    if (target && target->getPrimaryTemplate())
      c.edge(dest, c.symbol(target->getPrimaryTemplate()), RelationKind::Instantiates, p);
    if (target) {
      passArguments(call, target, from, p, potential, argumentOffset);
      flow.callResult(call, target, context);
    }
    return true;
  }
  bool VisitVarDecl(VarDecl *d) {
    if (d->hasInit()) {
      auto p = c.pos(d->getLocation());
      c.edge(c.owner(Decl::castFromDeclContext(d->getDeclContext()), p), c.symbol(d),
             RelationKind::Initializes, p, d->getType().getAsString());
      flow.initialize(d, d->getInit(), context);
    }
    return true;
  }
  bool VisitFieldDecl(FieldDecl *d) {
    if (d->hasInClassInitializer()) {
      auto p = c.pos(d->getLocation());
      c.edge(c.owner(Decl::castFromDeclContext(d->getDeclContext()), p), c.symbol(d),
             RelationKind::Initializes, p, d->getType().getAsString());
      flow.initialize(d, d->getInClassInitializer(), context);
    }
    return true;
  }
  bool VisitCXXConstructorDecl(CXXConstructorDecl *d) {
    for (auto *initializer : d->inits())
      if (initializer->isMemberInitializer() && initializer->isWritten()) {
        auto *member = initializer->getMember();
        c.edge(c.symbol(d), c.symbol(member), RelationKind::Initializes,
               c.pos(initializer->getSourceLocation()), member->getType().getAsString());
        flow.initialize(member, initializer->getInit(), context);
      }
    return true;
  }
  bool VisitValueDecl(ValueDecl *d) {
    c.typeUse(d, d->getType());
    return true;
  }
  bool VisitBinaryOperator(BinaryOperator *expr) {
    if (expr->isAssignmentOp())
      flow.value(expr, context);
    return true;
  }
  bool VisitUnaryOperator(UnaryOperator *expr) {
    if (expr->isIncrementDecrementOp())
      flow.value(expr, context);
    return true;
  }
  bool VisitReturnStmt(ReturnStmt *statement) {
    flow.returned(statement, context);
    return true;
  }
  bool VisitClassTemplateSpecializationDecl(ClassTemplateSpecializationDecl *d) {
    auto loc = d->getPointOfInstantiation();
    c.edge(c.symbol(d), c.symbol(d->getSpecializedTemplate()), RelationKind::Instantiates,
           c.pos(loc.isValid() ? loc : d->getLocation()));
    return true;
  }
  bool VisitFunctionDecl(FunctionDecl *d) {
    if (auto *primary = d->getPrimaryTemplate()) {
      auto loc = d->getPointOfInstantiation();
      c.edge(c.symbol(d), c.symbol(primary), RelationKind::Instantiates,
             c.pos(loc.isValid() ? loc : d->getLocation()));
    }
    return true;
  }
  bool VisitVarTemplateSpecializationDecl(VarTemplateSpecializationDecl *d) {
    auto loc = d->getPointOfInstantiation();
    c.edge(c.symbol(d), c.symbol(d->getSpecializedTemplate()), RelationKind::Instantiates,
           c.pos(loc.isValid() ? loc : d->getLocation()));
    return true;
  }
  bool VisitCXXConstructExpr(CXXConstructExpr *expr) {
    auto p = c.pos(expr->getExprLoc());
    auto from = c.owner(context, p), to = c.symbol(expr->getConstructor());
    auto args = c.arguments(expr);
    c.edge(from, to, RelationKind::Constructs, p, expr->getType().getAsString(), args);
    c.edge(from, to, RelationKind::Calls, p, expr->getType().getAsString(), args);
    passArguments(expr, expr->getConstructor(), from, p, false);
    return true;
  }
};
class ExtraConsumer : public ASTConsumer {
  Collector &collector;

public:
  explicit ExtraConsumer(Collector &c) : collector(c) {}
  void HandleTranslationUnit(ASTContext &ctx) override {
    Visitor visitor(collector);
    for (auto *d : ctx.getTranslationUnitDecl()->decls())
      if (d->getLocation().isValid() && !ctx.getSourceManager().isInSystemHeader(d->getLocation()))
        visitor.TraverseDecl(d);
  }
};
class Action : public ASTFrontendAction {
  std::shared_ptr<Collector> collector;

public:
  explicit Action(std::shared_ptr<Collector> c) : collector(std::move(c)) {}
  std::unique_ptr<ASTConsumer> CreateASTConsumer(CompilerInstance &ci, llvm::StringRef) override {
    collector->initialize(ci.getASTContext());
    ci.getPreprocessor().addPPCallbacks(std::make_unique<Includes>(*collector));
    IndexingOptions opts;
    opts.SystemSymbolFilter = IndexingOptions::SystemSymbolFilterKind::None;
    opts.IndexFunctionLocals = true;
    opts.IndexParametersInDeclarations = true;
    opts.IndexTemplateParameters = true;
    opts.IndexImplicitInstantiation = true;
    opts.DeferIndexingToEndOfTranslationUnit = true;
    std::vector<std::unique_ptr<ASTConsumer>> consumers;
    consumers.push_back(createIndexingASTConsumer(collector, opts, ci.getPreprocessorPtr()));
    consumers.push_back(std::make_unique<ExtraConsumer>(*collector));
    return std::make_unique<MultiplexConsumer>(std::move(consumers));
  }
};
class Factory : public tooling::FrontendActionFactory {
  std::shared_ptr<Collector> collector;

public:
  explicit Factory(std::shared_ptr<Collector> c) : collector(std::move(c)) {}
  std::unique_ptr<FrontendAction> create() override {
    return std::make_unique<Action>(collector);
  }
};
class SingleCommand : public tooling::CompilationDatabase {
  tooling::CompileCommand command;

public:
  explicit SingleCommand(tooling::CompileCommand c) : command(std::move(c)) {}
  std::vector<tooling::CompileCommand> getCompileCommands(llvm::StringRef) const override {
    return {command};
  }
};
} // namespace
Progress indexProject(Storage &db, const std::string &filename, unsigned jobs,
                      const std::function<void(const Progress &)> &callback) {
  auto start = std::chrono::steady_clock::now();
  std::string error;
  std::unique_ptr<tooling::CompilationDatabase> database =
      tooling::JSONCompilationDatabase::loadFromFile(filename, error,
                                                     tooling::JSONCommandLineSyntax::AutoDetect);
  if (!database)
    throw std::runtime_error(error);
  database =
      tooling::expandResponseFiles(std::move(database), llvm::vfs::createPhysicalFileSystem());
  struct Work {
    tooling::CompileCommand cmd;
    Unit unit;
  };
  std::vector<Work> pending;
  std::unordered_set<std::string> seen;
  std::unordered_set<std::string> activeFiles, failedFiles;
  std::unordered_map<std::string, std::string> digests;
  Progress progress;
  for (auto cmd : database->getAllCompileCommands()) {
    if (cmd.Directory.empty())
      cmd.Directory = fs::current_path().string();
    else
      cmd.Directory = path(cmd.Directory, fs::current_path().string());
    // ClangTool otherwise looks for builtin headers relative to semgraph itself.
    bool resourceOverride =
        std::any_of(cmd.CommandLine.begin(), cmd.CommandLine.end(), [](const std::string &arg) {
          return arg == "-resource-dir" || arg.starts_with("-resource-dir=");
        });
    if (!resourceOverride && !cmd.CommandLine.empty())
      cmd.CommandLine.insert(cmd.CommandLine.begin() + 1,
                             std::string("-resource-dir=") + SEMGRAPH_CLANG_RESOURCE_DIR);
    auto file = path(cmd.Filename, cmd.Directory);
    llvm::json::Array argv;
    for (auto &arg : cmd.CommandLine)
      argv.push_back(arg);
    auto command = llvm::formatv("{0}", llvm::json::Value(std::move(argv))).str();
    auto id = digestBytes("semgraph-v4\n" + file + "\n" + cmd.Directory + "\n" + command);
    if (!seen.insert(id).second)
      continue;
    activeFiles.insert(file);
    ++progress.total;
    bool current = db.current(id, command);
    if (current)
      for (auto &dep : db.dependencies(id)) {
        auto it = digests.find(dep.path);
        if (it == digests.end())
          it = digests.emplace(dep.path, digestFile(dep.path)).first;
        if (it->second != dep.digest) {
          current = false;
          break;
        }
      }
    if (current) {
      ++progress.skipped;
      ++progress.done;
      continue;
    }
    pending.push_back({std::move(cmd), {id, file, command}});
  }
  std::vector<UnitRecord> obsolete;
  for (auto &unit : db.units()) {
    if (seen.contains(unit.id))
      continue;
    if (activeFiles.contains(unit.file))
      obsolete.push_back(std::move(unit));
    else
      db.erase(unit.id);
  }
  if (callback)
    callback(progress);
  std::atomic_size_t next{};
  std::mutex guard;
  std::vector<std::jthread> workers;
  for (unsigned i = 0; i < std::min<size_t>(std::max(1u, jobs), pending.size()); ++i)
    workers.emplace_back([&] {
      while (true) {
        auto n = next.fetch_add(1);
        if (n >= pending.size())
          break;
        auto &work = pending[n];
        Unit unit = std::move(work.unit);
        bool ok = false;
        std::string messages;
        try {
          if (work.cmd.CommandLine.empty())
            throw std::runtime_error("Empty compiler command");
          if (!fs::is_directory(work.cmd.Directory))
            throw std::runtime_error("Compilation directory does not exist: " + work.cmd.Directory);
          SingleCommand single(work.cmd);
          llvm::raw_string_ostream diagnosticOutput(messages);
          DiagnosticOptions diagnosticOptions;
          Diagnostics diagnostics(diagnosticOutput, diagnosticOptions);
          auto fs = llvm::vfs::createPhysicalFileSystem();
          tooling::ClangTool tool(single, {unit.file}, std::make_shared<PCHContainerOperations>(),
                                  std::move(fs));
          tool.setDiagnosticConsumer(&diagnostics);
          auto c = std::make_shared<Collector>(unit, work.cmd.Directory);
          c->file(unit.file);
          Factory factory(c);
          ok = tool.run(&factory) == 0 && !diagnostics.failed;
          diagnosticOutput.flush();
          std::lock_guard lock(guard);
          if (ok)
            db.replace(unit);
        } catch (const std::exception &e) {
          messages += std::string(e.what()) + "\n";
          ok = false;
        }
        std::lock_guard lock(guard);
        ++progress.done;
        if (!ok) {
          ++progress.failed;
          failedFiles.insert(unit.file);
        }
        progress.file = unit.file;
        progress.diagnostics = std::move(messages);
        if (callback)
          callback(progress);
      }
    });
  workers.clear();
  for (auto &unit : obsolete)
    if (!failedFiles.contains(unit.file))
      db.erase(unit.id);
  progress.durationMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now() - start)
                            .count();
  rusage usage{};
  getrusage(RUSAGE_SELF, &usage);
  progress.peakRssKiB = usage.ru_maxrss;
  db.saveRun(progress);
  return progress;
}
} // namespace semgraph
