#pragma once

#include "frontend/ast.h"
#include "frontend/const_eval.h"

#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace nife {

class Sema {
public:
    Sema(Program& program, Diagnostics& diagnostics, bool shared = false);

    bool analyze();

private:
    enum class LocalKind { Value, OwnedParam, BorrowedParam, Binding, View, Capture, Const };

    struct LocalInfo {
        Type type = Type::Error;
        bool isMutable = false;
        int slot = -1;
        Mode mode = Mode::Value;
        LocalKind kind = LocalKind::Value;
        LocalKind capturedKind = LocalKind::Value;
        bool frameEnv = false;
        int ownerSlot = -1;
        BoundProvenance provenance;
        ConstValue constantValue;
    };

    struct PlaceInfo {
        Type type = Type::Error;
        bool isMutable = false;
        LocalKind kind = LocalKind::Value;
        Mode mode = Mode::Value;
    };

    struct ViewInfo {
        int slot = -1;
        int ownerSlot = -1;
        Mode mode = Mode::In;
        Type type = Type::Error;
        bool valid = false;
    };

    struct OwnershipFlow;

    struct CallLookup {
        int ctorId = -1;
        int enumId = -1;
        int structTemplateId = -1;
        int enumTemplateId = -1;
        int functionTemplateId = -1;
        std::string target;
        bool inaccessible = false;
        bool ctorPrivate = false;
        bool enumPrivate = false;
        bool ambiguous = false;
    };

    struct EnumLookup {
        enum class Status { NotFound, Found, TemplateFound, Private, Ambiguous };
        Status status = Status::NotFound;
        int enumId = -1;
        int templateId = -1;
    };

    struct EnumValueLookup {
        enum class Status { NotEnumPath, Found, UnknownVariant, Private, Ambiguous, EnumType, TemplateFound, TemplateUnknownVariant };
        Status status = Status::NotEnumPath;
        int enumId = -1;
        int templateId = -1;
        int variant = -1;
        std::int32_t discriminant = 0;
        std::string enumName;
        std::string variantName;
    };

    enum class InstanceState { InProgress, Complete, Failed };

    struct GenericIdentity {
        enum class Kind { Function, Method, EnumMethod, InterfaceMethod };
        Kind kind = Kind::Function;
        int templateIndex = -1;
        int methodTemplateIndex = -1;
        int ownerId = -1;
        int interfaceId = -1;
        int implId = -1;
        bool interfaceDefault = false;
        std::string methodName;
        std::string argsKey;
        std::string display;
        std::string templateDisplay;

        bool sameTemplate(const GenericIdentity& other) const {
            if (kind != other.kind) return false;
            if (kind == Kind::Function) return templateIndex == other.templateIndex;
            if (kind == Kind::InterfaceMethod) {
                return interfaceId == other.interfaceId &&
                       interfaceDefault == other.interfaceDefault &&
                       implId == other.implId &&
                       methodTemplateIndex == other.methodTemplateIndex &&
                       methodName == other.methodName;
            }
            if (templateIndex >= 0 || other.templateIndex >= 0) {
                return templateIndex == other.templateIndex &&
                       methodTemplateIndex == other.methodTemplateIndex &&
                       methodName == other.methodName;
            }
            return ownerId == other.ownerId &&
                   methodTemplateIndex == other.methodTemplateIndex &&
                   methodName == other.methodName;
        }
    };

    struct StructInstance {
        InstanceState state = InstanceState::InProgress;
        int structId = -1;
    };

    struct EnumInstance {
        InstanceState state = InstanceState::InProgress;
        int enumId = -1;
    };

    struct DelegateInstance {
        InstanceState state = InstanceState::InProgress;
        int delegateId = -1;
    };

    struct FunctionInstance {
        InstanceState state = InstanceState::InProgress;
        int functionIndex = -1;
    };

    struct MethodInstance {
        InstanceState state = InstanceState::InProgress;
        int functionIndex = -1;
    };

    struct PendingFunctionCheck {
        int functionIndex = -1;
        std::vector<GenericIdentity> chain;
        std::string display;
        bool isMethod = false;
        bool isEnumMethod = false;
        bool isInterfaceMethod = false;
        std::string instanceKey;
    };

    struct InterfaceInfo {
        bool registered = false;
        bool resolved = false;
        bool invalid = false;
        bool cyclic = false;
        std::vector<int> supertraits;
        std::vector<int> closure;
        std::vector<int> methodOrder;
        std::unordered_map<std::string, int> methods;
        std::unordered_set<std::string> invalidMethods;
    };

    struct ImplInfo {
        bool registered = false;
        bool valid = false;
        int implId = -1;
        int interfaceId = -1;
        Type self = Type::Error;
        std::string selfMangle;
        std::string canonicalKey;
        bool ownerIsEnum = false;
        int ownerId = -1;
        std::string ownerName;
        std::string ownerNamespace;
        std::unordered_map<std::string, int> methods;
        std::unordered_map<std::string, int> genericMethods;
        std::unordered_map<std::string, std::unordered_map<std::string, Type>>
            genericOverrideBindings;
        std::unordered_set<std::string> invalidMethods;
    };

    struct InterfaceLookup {
        enum class Status { NotFound, Found, Ambiguous, Private };
        Status status = Status::NotFound;
        int interfaceId = -1;
        std::string qualifiedName;
    };

    struct ActiveClosure {
        std::vector<ClosureCapture> captures;
        std::vector<std::vector<Expr*>> envLoads;
        std::unordered_map<std::string, int> byName;
        bool invalid = false;
    };

    using FrameEnvState = std::unordered_map<std::string, bool>;

    struct OperatorInfo {
        int functionIndex = -1;
        std::string namespaceName;
        std::string kind;
        std::string spelling;
        std::string sigKey;
        std::string qualifiedName;
        bool isPublic = false;
        bool isConversion = false;
    };

    struct OperatorLookup {
        enum class Status { Found, NotFound, Ambiguous, Private };
        Status status = Status::NotFound;
        int functionIndex = -1;
    };

    struct PendingBoundObligation {
        SourceLoc loc;
        std::string display;
        std::string templateDisplay;
        const std::vector<TypeParam>* params = nullptr;
        std::vector<Type> args;
        int functionIndex = -1;
    };

    void reportError(SourceLoc loc, std::string code, std::string message);
    Type concreteStructType(int structId) const;

    // Interface, supertrait, bound, impl, and concrete dispatch helpers.
    InterfaceLookup lookupInterface(const std::string& name, const std::string& namespaceName,
                                    const std::vector<UsingDecl>& usings) const;
    bool isNonInterfaceSymbol(const std::string& name, const std::string& namespaceName,
                              const std::vector<UsingDecl>& usings) const;
    bool isKnownNamespaceName(const std::string& name) const;
    std::string interfaceQualifiedName(int interfaceId) const;
    void registerInterfaces();
    void resolveImports();
    void resolveDelegates();
    void resolveOperators();
    std::string operatorDisplayName(TokenKind op) const;
    std::string operatorKindName(TokenKind op, std::size_t arity) const;
    std::string operatorSignatureKey(const std::string& kind, const std::vector<Type>& operands,
                                     const Type* target = nullptr) const;
    OperatorLookup lookupOperator(const std::string& kind, const std::vector<Type>& operands,
                                  const Type* target, const Function& caller) const;
    bool hasOperatorKind(const std::string& kind) const;
    bool isOperatorValueType(const Type& type) const;
    bool resolveEquality(Expr& e, const Type& type, bool inequality);
    Type finishOperatorCall(Expr& out, int functionIndex,
                            std::vector<std::unique_ptr<Expr>> operands,
                            const std::string& display, SourceLoc loc, bool operandsChecked);
    Type checkUnaryWithOperators(Expr& e, Type expected);
    Type checkBinaryWithOperators(Expr& e, Type expected);
    Type checkCastWithOperators(Expr& e);
    bool clonePlaceExpr(const Expr& src, std::unique_ptr<Expr>& out) const;
    bool isPureFieldChain(const Expr* expr) const;
    bool tryUserCompoundAssign(Expr& e, const Type& lhsType, bool fieldTarget,
                               Type& actualOut);
    bool isConversionEndpointType(const Type& type) const;
    Type delegateTypeFor(int id) const;
    bool validDelegateValueType(const Type& type, bool allowVoid) const;
    bool resolveDelegateSignature(DelegateDef& def);
    int functionIndexForDelegateReference(const std::string& path, const DelegateDef& delegate,
                                          SourceLoc loc, bool& foundSymbol);
    int ensureDelegateThunk(int targetIndex, const DelegateDef& delegate, SourceLoc loc);
    Type checkDelegateFunctionReference(Expr& expr, const std::string& path, const Type& expected);
    Type checkDelegateFunctionLiteral(Expr& expr, const Type& expected);
    Type finishDelegateCall(Expr& expr, const DelegateDef& delegate, const std::vector<Type>& paramTypes);
    void checkDelegateFunction(Function& fn, bool literal);
    bool isCaptureTypeAllowed(const Type& type, std::vector<int>& activeStructs,
                              std::vector<int>& activeEnums) const;
    bool isCaptureTypeAllowed(const Type& type) const;
    std::uint32_t captureAlignment(const Type& type) const;
    Type lowerCaptureRead(Expr& expr, const LocalInfo& local);
    bool checkDelegateEscape(const Expr& expr, const std::string& context, bool allowFrameEnv);
    FrameEnvState snapshotFrameEnv() const;
    void restoreFrameEnv(const FrameEnvState& state);
    void applyFrameEnv(const FrameEnvState& state);
    LocalInfo* findLocalMutable(const std::string& name);
    void resolveInterfaces();
    void computeInterfaceClosures();
    bool resolveInterfaceConstraint(TypeBound& bound, const std::string& namespaceName,
                                    const std::vector<UsingDecl>& usings,
                                    const std::string& context);
    void resolveTemplateBounds();
    bool resolveBoundsForParams(std::vector<TypeParam>& params, const std::string& namespaceName,
                                const std::vector<UsingDecl>& usings,
                                const std::string& declName,
                                const std::vector<TypeParam>* outerParams = nullptr);
    std::string implCanonicalKey(int interfaceId, const Type& self) const;
    const ImplInfo* findImpl(int interfaceId, const Type& self) const;
    bool isNominalType(const Type& type) const;
    bool isInterfaceAccessible(const InterfaceDef& def, const std::string& namespaceName) const;
    bool isInterfaceInScope(const InterfaceDef& def, const Function& caller) const;
    bool isTargetTypeAccessible(const Type& type, const std::string& namespaceName) const;
    bool exprRootedAtThis(const Expr* expr) const;
    void registerImpls();
    bool resolveImplTarget(ImplDef& def, ImplInfo& info, Type& resolvedTarget);
    void checkImplContracts();
    void appendImplFunctions(ImplDef& def, ImplInfo& info, const InterfaceDef& iface,
                             const InterfaceInfo& interfaceInfo);
    bool interfaceImplProvidesMethod(const InterfaceDef& iface, const InterfaceInfo& info,
                                     const ImplInfo& impl, const std::string& methodName) const;
    Type dispatchSelectedInterfaceMethod(Expr& e, const InterfaceDef& iface,
                                         const InterfaceInfo& info, const ImplInfo& impl);
    Type resolveInterfaceGenericMethodCall(Expr& e, const Function& ifaceMethod,
                                           const InterfaceDef& iface, const InterfaceInfo& info,
                                           const ImplInfo& impl);
    Type resolveInterfaceNonGenericOverrideCall(
        Expr& e, const Function& ifaceMethod, const InterfaceDef& iface, const ImplInfo& impl,
        int overrideIndex, const std::unordered_map<std::string, Type>& binding);
    int instantiateInterfaceMethod(const InterfaceDef& iface, const InterfaceInfo& info,
                                   const ImplInfo& impl, const Function& ifaceMethod,
                                   const std::vector<Type>& methodArgs, SourceLoc loc,
                                   bool& usedDefault);
    Type failMethodCall(Expr& e);
    Type resolveMethodTarget(Expr& e, int methodIndex, const std::string& ownerKind,
                             const std::string& ownerName, const std::string& ownerNamespace);
    bool prepareMethodReceiver(Expr& e, const Function& method, const std::string& ownerKind,
                               const std::string& ownerName, const std::string& ownerNamespace,
                               int& rootSlot, Mode& receiverMode);
    void forwardMethodCall(Expr& e, int methodIndex);
    Type resolveGenericMethodCall(Expr& e, const Function& methodTmpl,
                                  const std::vector<TypeParam>& ownerTypeParams,
                                  const std::vector<Type>& ownerArgs, bool ownerIsEnum, int ownerId,
                                  const std::string& ownerName, const std::string& ownerNamespace);
    Type dispatchInterfaceDotCall(Expr& e, const Type& receiverType, bool& handled);
    Type dispatchDefaultSelfCall(Expr& e, bool& handled);
    Type dispatchBoundInterfaceCall(Expr& e, const Type& receiverType,
                                    const std::vector<int>& closureInterfaces,
                                    bool defaultSelf, bool& handled);
    std::vector<int> expandBoundClosure(const BoundProvenance& provenance) const;
    void recordBoundObligation(const std::vector<TypeParam>& params,
                                const std::vector<Type>& args, SourceLoc loc,
                                const std::string& templateDisplay,
                                const std::string& display, int functionIndex);
    bool checkBoundObligation(const PendingBoundObligation& obligation);
    void resolvePendingBoundObligations();
    Type checkInterfaceQualifiedCall(Expr& e, const InterfaceDef& iface,
                                     const InterfaceInfo& info);
    Type checkMethodCall(Expr& e);
    bool isValidTypeArgument(const Type& type) const;
    bool validateTypeParams(const std::vector<TypeParam>& params, const std::string& declName);
    bool validateMethodTypeParams(const Function& method, const std::vector<TypeParam>& ownerParams,
                                  const std::string& ownerKind, const std::string& ownerName);
    bool validateEnumDeclaration(EnumDef& def);
    bool resolveEnumDiscriminants(EnumDef& def);
    void validateAndRegisterTemplates();
    void validateStructTemplate(int index);
    void validateFunctionTemplate(int index);
    void validateEnumTemplate(int index);
    void validateDelegateTemplate(int index);
    int findStructTemplateIndex(const std::string& name, const std::string& namespaceName,
                                const std::vector<UsingDecl>& usings) const;
    int findEnumTemplateIndex(const std::string& name, const std::string& namespaceName,
                              const std::vector<UsingDecl>& usings) const;
    int findDelegateTemplateIndex(const std::string& name, const std::string& namespaceName,
                                  const std::vector<UsingDecl>& usings) const;
    bool resolveConcreteTypeArgs(const std::vector<Type>& rawArgs,
                                 const std::vector<TypeParam>& params,
                                 const std::string& targetName, const std::string& targetKind,
                                 const std::string& namespaceName,
                                 const std::vector<UsingDecl>& usings, SourceLoc loc,
                                 std::vector<Type>& resolved, bool allowLocalConstants = true);
    int instantiateStructTemplate(int templateIndex, const std::vector<Type>& args, SourceLoc loc);
    int instantiateEnumTemplate(int templateIndex, const std::vector<Type>& args, SourceLoc loc);
    int instantiateDelegateTemplate(int templateIndex, const std::vector<Type>& args, SourceLoc loc);
    int instantiateEnumFromExprArgs(int templateIndex, const std::vector<Type>& rawArgs, SourceLoc loc);
    int instantiateFunctionTemplate(int templateIndex, const std::vector<Type>& args, SourceLoc loc);
    int instantiateMethodTemplate(int ownerStructId, const std::string& methodName,
                                  const std::vector<Type>& methodArgs, SourceLoc loc);
    int instantiateEnumMethodTemplate(int ownerEnumId, const std::string& methodName,
                                      const std::vector<Type>& methodArgs, SourceLoc loc);
    bool checkMethodGenericChain(const StructDef& owner, const std::string& methodName, SourceLoc loc);
    bool checkEnumMethodGenericChain(const EnumDef& owner, const std::string& methodName, SourceLoc loc);
    bool validateMethodClone(Function& clone, const StructDef& owner);
    bool validateEnumMethodClone(Function& clone, const EnumDef& owner);
    bool checkGenericChain(const GenericIdentity& identity, SourceLoc loc);
    std::vector<GenericIdentity> extendChain(const GenericIdentity& identity) const;
    void finishPendingInstance(const PendingFunctionCheck& entry, bool hadErrors);
    bool containsGenericDerived(const Type& type, std::vector<int>& active) const;
    void checkGenericABIBoundary(Function& fn);
    bool unifyGenericPattern(const Type& pattern, const Type& actual,
                             const std::string& namespaceName,
                             const std::vector<UsingDecl>& usings, SourceLoc loc,
                             std::unordered_map<std::string, Type>& bindings, bool& conflict,
                             const std::vector<TypeParam>* params = nullptr);
    bool finalizeInferredGenericArgs(const std::vector<TypeParam>& params,
                                     const std::unordered_map<std::string, Type>& bindings,
                                     bool argError, SourceLoc loc,
                                     std::vector<Type>& concreteArgs);
    Type checkGenericFunctionCall(Expr& e, int templateIndex);
    Type checkGenericConstruct(Expr& e, int templateIndex);
    Type checkGenericEnumVariantCall(Expr& e, int templateIndex);
    void validateArgumentMode(Expr& arg, bool hasParam, Mode paramMode, const std::string& callee,
                              std::unordered_map<int, Mode>& borrows);
    const LocalInfo* directView(const Expr& expr) const;
    bool isGenericMethodTemplate(const Function& fn) const;

    void checkFunction(Function& fn);
    void checkStmt(Stmt& stmt, Function& fn);
    void checkViewDecl(Stmt& stmt, Function& fn);
    Type checkExpr(Expr& expr, Type expected);
    CallLookup lookupCall(const std::string& name, const Function& caller) const;
    Type checkCall(Expr& expr);
    Type checkConstruct(Expr& expr);
    EnumLookup lookupEnumName(const std::string& name, const std::string& namespaceName,
                              const std::vector<UsingDecl>& usings) const;
    bool enumPathRootIsValue(const Expr& expr) const;
    EnumValueLookup lookupEnumValueExpr(const Expr& expr) const;
    EnumValueLookup lookupEnumPath(const std::string& path, const std::string& namespaceName,
                                   const std::vector<UsingDecl>& usings) const;
    void applyEnumValue(Expr& expr, int enumId, int variant) const;
    Type enumTypeFor(int enumId) const;
    void validateEnums();
    void resolveEnumPayloads();
    void checkMatch(Stmt& stmt, Function& fn);
    using PatternNames = std::unordered_set<std::string>;
    void joinPatternOrigins(BoundProvenance& into, const BoundProvenance& other) const;
    void checkPattern(Pattern& pattern, const Type& expected, const BoundProvenance& provenance,
                      PatternNames& names);
    template <typename Arm, typename CheckBody>
    bool checkMatchArms(Expr* scrutinee, SourceLoc loc, std::vector<Arm>& arms, CheckBody checkBody);
    Type checkMatchExpr(Expr& expr, Type expected);
    Type checkIndex(Expr& expr);
    bool rewriteImplicitField(Expr& expr);
    static const Expr* placeRoot(const Expr* expr);
    Type resolveType(Type type, const std::string& namespaceName,
                     const std::vector<UsingDecl>& usings, SourceLoc loc, bool typeArgument = false,
                     bool allowLocalConstants = true);
    void resolveStructsAndLayout();
    void resolveFunctionSignatures();
    void resolveInstanceSignature(Function& clone, const Function& tmpl);
    std::uint32_t valueSize(const Type& type) const;
    int valueSlots(const Type& type) const;
    int allocateLocalSlots(int slots, SourceLoc loc);
    bool computeStructLayout(StructDef& def);
    bool computeEnumLayout(EnumDef& def);
    void ensureLayoutStates();
    bool completePendingGenericLayouts(bool focusIsEnum, int focusId);
    bool cycleInvolvesEnum(const std::pair<bool, int>& target) const;
    bool checkNumericStructFields(int structId, const std::string& prefix,
                                  std::vector<int>& active, std::vector<char>& valid,
                                  std::string& reason) const;
    bool checkNumericStruct(const Type& type, std::string& reason) const;
    bool typeContainsDelegate(const Type& type, std::vector<int>& active) const;
    void checkBorrow(const Expr& arg);
    void checkArgument(Expr& arg, bool hasParam, Type paramType, Mode paramMode,
                       const std::string& callee, std::unordered_map<int, Mode>& borrows,
                       bool nativeBoundary = false, bool alreadyChecked = false);
    void consumeOwner(Expr& expr, bool dropping = false);
    void checkValue(Expr& expr, const Type& expected);
    void checkOwnership(const Function& fn);
    Type finishType(Expr& expr, Type actual, Type expected, SourceLoc loc);
    Type checkPair(Expr& a, Expr& b, Type expected);
    const LocalInfo* findLocal(const std::string& name) const;
    std::unordered_map<std::string, ConstValue> visibleLocalConstants() const;
    bool checkIntLiteralRange(const Expr& expr, Type target, bool negated);
    bool hasLocalNonConstantSymbol(const std::string& name) const;
    bool alwaysReturns(const Stmt& stmt) const;
    void collectWitnessTypeParams(const Function& fn,
                                  std::unordered_set<std::string>& out) const;

    Program& program_;
    Diagnostics& diags_;
    std::unique_ptr<ConstEvaluator> constEval_;
    const Function* currentFunction_ = nullptr;
    std::vector<std::unordered_set<std::string>> witnessTypeParamScopes_;
    bool inMatchGuard_ = false;
    std::unordered_map<std::string, int> structs_;
    std::unordered_map<std::string, int> enums_;
    std::unordered_map<std::string, int> interfaces_;
    std::unordered_map<std::string, int> implByKey_;
    std::vector<InterfaceInfo> interfaceInfos_;
    std::vector<ImplInfo> implInfos_;
    std::unordered_map<std::string, int> functions_;
    std::unordered_map<std::string, int> delegates_;
    std::unordered_map<std::string, int> delegateThunks_;
    int nextDelegateLiteral_ = 0;
    std::vector<OperatorInfo> operators_;
    std::unordered_map<std::string, std::vector<int>> operatorsBySig_;
    std::vector<ActiveClosure> closureContexts_;
    std::vector<ClosureCapture> lastClosureCaptures_;
    std::vector<std::vector<Expr*>> lastClosureEnvLoads_;
    bool lastClosureInvalid_ = false;
    std::unordered_map<std::string, int> methods_;
    std::unordered_map<std::string, int> enumMethods_;
    std::unordered_map<std::string, int> structTemplateIndices_;
    std::unordered_map<std::string, int> enumTemplateIndices_;
    std::unordered_map<std::string, int> functionTemplateIndices_;
    std::unordered_map<std::string, int> delegateTemplateIndices_;
    std::unordered_map<std::string, int> structTemplateMethods_;
    std::unordered_map<std::string, int> enumTemplateMethods_;
    std::unordered_map<std::string, int> concreteStructMethodTemplates_;
    std::unordered_map<std::string, int> concreteEnumMethodTemplates_;
    std::unordered_set<std::string> invalidEnumMethods_;
    std::unordered_set<std::string> invalidStructMethods_;
    std::unordered_set<std::string> invalidEnumTemplateMethods_;
    std::unordered_set<std::string> invalidStructTemplateMethods_;
    std::unordered_set<int> invalidStructTemplates_;
    std::unordered_set<int> invalidEnumTemplates_;
    std::unordered_set<int> invalidFunctionTemplates_;
    std::unordered_set<int> invalidDelegateTemplates_;
    std::unordered_map<std::string, StructInstance> structInstances_;
    std::unordered_map<std::string, EnumInstance> enumInstances_;
    std::unordered_map<std::string, DelegateInstance> delegateInstances_;
    std::unordered_map<std::string, FunctionInstance> functionInstances_;
    std::unordered_map<std::string, MethodInstance> methodInstances_;
    std::unordered_map<std::string, MethodInstance> enumMethodInstances_;
    std::unordered_map<std::string, MethodInstance> interfaceMethodInstances_;
    std::unordered_map<int, std::string> activeStructTemplates_;
    std::unordered_map<int, std::string> activeEnumTemplates_;
    std::unordered_map<int, std::string> activeDelegateTemplates_;
    std::vector<GenericIdentity> currentChain_;
    std::vector<PendingFunctionCheck> pendingChecks_;
    std::vector<PendingBoundObligation> pendingBoundObligations_;
    std::unordered_set<int> boundFailedFunctions_;
    std::unordered_set<std::string> reportedBoundDiagnostics_;
    bool boundsReady_ = false;
    bool reportedBoundFailure_ = false;
    bool deferGenericLayout_ = false;
    std::vector<std::pair<Type, SourceLoc>> pendingArraySizes_;
    std::vector<std::pair<Type, SourceLoc>> pendingCopyArgs_;
    std::string instantiationContext_;
    std::vector<int> structLayoutState_;
    std::vector<int> enumLayoutState_;
    std::vector<std::pair<bool, int>> layoutActive_;
    std::vector<std::unordered_map<std::string, LocalInfo>> scopes_;
    std::unordered_set<int> moveSlots_;
    std::unordered_map<int, PlaceInfo> ownerPlaces_;
    std::unordered_map<int, ViewInfo> viewSlots_;
    int currentLocalCount_ = 0;
    int loopDepth_ = 0;
    int unsafeDepth_ = 0;
    bool captureActive_ = false;
    bool allowRecursiveDelegateCapture_ = false;
    bool captureHasThis_ = false;
    std::unordered_set<std::string> captureFieldNames_;
    std::vector<std::unordered_map<std::string, LocalInfo>> captureScopes_;
    const std::vector<std::unordered_map<std::string, LocalInfo>>* pendingCaptureScopes_ = nullptr;
    int mainIndex_ = -1;
    bool shared_ = false;
    bool allowSyntheticThisValue_ = false;
    const std::unordered_set<std::string>* symbolicTypeParams_ = nullptr;
    const std::unordered_set<std::string>* symbolicConstParams_ = nullptr;
};

} // namespace nife
