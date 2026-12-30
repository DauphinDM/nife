#pragma once

#include "frontend/ast.h"
#include "frontend/token.h"

#include <utility>
#include <vector>

namespace nife {

class Parser {
public:
    Parser(std::vector<Token> tokens, Diagnostics& diagnostics);

    Program parse();

private:
    const Token& peek(std::size_t ahead = 0) const;
    const Token& advance();
    bool at(TokenKind kind) const;
    bool match(TokenKind kind);
    bool atEnd() const;
    void errorAt(const Token& tok, const std::string& code, const std::string& message);
    void errorHere(const std::string& code, const std::string& message);
    Token expect(TokenKind kind, const std::string& what);
    std::string parseQualifiedName();

    Type parseType();
    void parseTypeArgumentList(std::vector<Type>& typeArgs);
    int constArgPrecedence(TokenKind kind, bool extended = false) const;
    std::unique_ptr<Expr> parseConstArgExpression(int minPrec, bool extended = false);
    std::unique_ptr<Expr> parseConstArgBinary(int minPrec, bool extended);
    std::unique_ptr<Expr> parseConstArgExpressionFrom(std::unique_ptr<Expr> lhs, int minPrec,
                                                      bool extended = false);
    std::unique_ptr<Expr> parseConstArgUnary(bool extended = false);
    std::unique_ptr<Expr> parseConstArgPrimary(bool extended = false);
    Type parseConstArgCastType();
    std::unique_ptr<Expr> constArgExprFromType(const Type& type) const;
    Type constArgTypeFromExpr(std::unique_ptr<Expr> expr) const;
    bool atTypeClosingGt() const;
    bool matchTypeClosingGt();
    bool atTurbofish() const;
    std::vector<Type> parseTurbofish();
    void parseTypeParameterList(std::vector<TypeParam>& typeParams);
    void applyTypeParams(Type& type, const std::vector<TypeParam>& typeParams);
    bool isActiveTypeParam(const std::string& name) const;
    bool isActiveConstParam(const std::string& name) const;
    bool exprUsesActiveConstParam(const Expr& expr) const;
    bool exprUsesConstParam(const Expr& expr, const std::vector<TypeParam>& params) const;
    void pushTypeParamScope(const std::vector<TypeParam>& typeParams);
    void popTypeParamScope(std::size_t previousSize);
    Mode parseMode();
    std::string parseLibrary();
    std::unique_ptr<StructDef> parseStruct(bool isPublic,
                                           std::vector<std::unique_ptr<Function>>& functions);
    std::unique_ptr<EnumDef> parseEnum(bool isPublic,
                                       std::vector<std::unique_ptr<Function>>& functions);
    std::unique_ptr<InterfaceDef> parseInterface(bool isPublic);
    std::unique_ptr<ImplDef> parseImpl();
    void parseInterfaceMember(InterfaceDef& def);
    void parseImplMember(ImplDef& def);
    std::unique_ptr<Function> parseFunction(bool isPublic);
    std::unique_ptr<ConstDecl> parseConstantRest(bool isPublic, SourceLoc loc);
    std::unique_ptr<DelegateDef> parseDelegateRest(bool isPublic, SourceLoc loc);
    std::unique_ptr<OperatorDef> parseOperatorRest(bool isPublic, SourceLoc loc);
    bool looksLikeFunctionLiteral() const;
    std::unique_ptr<Expr> parseFunctionLiteral();
    bool atNestedConst() const;
    void rejectNestedConst();
    void skipConstRecovery();
    void parseParameterList(Function& fn);
    void parseFunctionBody(Function& fn);
    std::unique_ptr<Stmt> parseBlock();
    std::unique_ptr<Stmt> parseStatement();
    std::unique_ptr<Stmt> parseMatch();
    Pattern parsePattern();
    Pattern parsePatternPrimary();
    void parsePatternPayload(Pattern& pattern);
    void parsePatternStruct(Pattern& pattern);
    void parsePatternTypeArgs(Pattern& pattern);
    void parsePatternTypeAscription(Pattern& pattern);
    void recoverMalformedPattern();
    bool atPatternEnd() const;
    void parsePatternList(std::vector<Pattern>& patterns, std::unique_ptr<Expr>& guard);
    void skipGuardToArrow();
    std::unique_ptr<Expr> parseMatchExpr();
    std::unique_ptr<Stmt> parseVarDecl(bool isMut);
    std::unique_ptr<Stmt> parseForInit();
    std::unique_ptr<Stmt> parseViewDecl(Mode mode);
    std::unique_ptr<Expr> parseExpr();
    std::unique_ptr<Expr> parseAssignment();
    std::unique_ptr<Expr> parseTernary();
    std::unique_ptr<Expr> parseBinary(int minPrec);
    std::unique_ptr<Expr> parseUnary();
    std::unique_ptr<Expr> parsePrimary();
    std::unique_ptr<Expr> parseCall(std::string name, SourceLoc loc);
    void parseArguments(Expr& e);
    void skipNestedDeclaration();
    void skipOperatorDeclaration();
    void recoverMalformedDeclaration();

    std::vector<Token> tokens_;
    std::size_t pos_ = 0;
    std::vector<std::pair<std::string, bool>> activeTypeParams_;  // name, isConst
    Diagnostics& diags_;
};

}
