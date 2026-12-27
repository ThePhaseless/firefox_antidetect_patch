/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// fingerprint/webgl/interpolator-noise.
//
// Two GPUs differ in the tiny errors of the plane equation of every interpolated
// value. This step gives each seed errors of that kind: every float varying of a
// fragment shader is read as
//
//   v' = v + dFdx(v) * ex + dFdy(v) * ey
//
// that is v evaluated (ex, ey) pixels away, with ex and ey two triangle waves of
// gl_FragCoord.xy whose direction, period (24 to 160 pixels) and phase come from
// the seed. The offset depends only on the position, so two varyings with the
// same values stay equal; a constant varying has no derivative and stays exact.
//
// Left as written: flat varyings, integers, arrays, matrices, structs; every
// varying that reaches the coordinate (or lod, gradient, offset) of a texture
// call through assignments, parameters and returns, followed without regard to
// flow; and the whole shader when its declared varyings leave no free vector
// for gl_FragCoord.

#include "compiler/translator/tree_ops/StealthInterpolatorNoise.h"

#include <GLSLANG/StealthInterpolatorNoiseScope.h>

#include <cmath>
#include <map>
#include <set>
#include <vector>

#include "compiler/translator/Compiler.h"
#include "compiler/translator/ImmutableString.h"
#include "compiler/translator/SymbolTable.h"
#include "compiler/translator/tree_util/FindMain.h"
#include "compiler/translator/tree_util/IntermNode_util.h"
#include "compiler/translator/tree_util/IntermTraverse.h"

namespace sh
{

namespace
{

// The largest offset, in pixels.
constexpr float kAmplitude = 1.0f / 4096.0f;

thread_local uint64_t sSeed    = 0;
thread_local bool sLastApplied = false;

// splitmix64 (Steele, Lea, Flood): one independent value per (seed, index).
float Unit(uint64_t seed, uint64_t index)
{
    uint64_t z = seed + 0x9e3779b97f4a7c15ull * (index + 1) + 0x73746c7468696e70ull;
    z          = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
    z          = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
    z ^= z >> 31;
    return static_cast<float>(z >> 40) / static_cast<float>(1 << 24);
}

bool IsFragmentInput(TQualifier qualifier)
{
    switch (qualifier)
    {
        case EvqVaryingIn:
        case EvqFragmentIn:
        case EvqSmoothIn:
        case EvqCentroidIn:
        case EvqFlatIn:
            return true;
        default:
            return false;
    }
}

bool CanMove(const TType &type)
{
    return type.getQualifier() != EvqFlatIn && type.getBasicType() == EbtFloat &&
           !type.isArray() && !type.isMatrix();
}

// Every variable and user function an expression reads.
class ReadsTraverser : public TIntermTraverser
{
  public:
    explicit ReadsTraverser(std::set<int> *reads)
        : TIntermTraverser(true, false, false), mReads(reads)
    {}

    void visitSymbol(TIntermSymbol *node) override
    {
        mReads->insert(node->variable().uniqueId().get());
    }

    bool visitAggregate(Visit, TIntermAggregate *node) override
    {
        if (node->getOp() == EOpCallFunctionInAST)
        {
            mReads->insert(node->getFunction()->uniqueId().get());
        }
        return true;
    }

  private:
    std::set<int> *const mReads;
};

std::set<int> Reads(TIntermNode *node)
{
    std::set<int> reads;
    ReadsTraverser traverser(&reads);
    node->traverse(&traverser);
    return reads;
}

// Walks the shader once: which values feed which (mFeeds[x] is what x is made
// of), what feeds a texture coordinate, and which fragment inputs are declared
// and read.
class FlowTraverser : public TIntermTraverser
{
  public:
    FlowTraverser() : TIntermTraverser(true, false, false) {}

    bool visitDeclaration(Visit, TIntermDeclaration *node) override
    {
        for (TIntermNode *declarator : *node->getSequence())
        {
            if (TIntermSymbol *symbol = declarator->getAsSymbolNode())
            {
                const TType &type = symbol->getType();
                if (IsFragmentInput(type.getQualifier()))
                {
                    if (type.getStruct() != nullptr)
                    {
                        mStructInput = true;
                    }
                    else
                    {
                        mInputVectors +=
                            (type.isMatrix() ? type.getCols() : 1u) * type.getArraySizeProduct();
                    }
                }
            }
            else
            {
                declarator->traverse(this);
            }
        }
        return false;
    }

    bool visitGlobalQualifierDeclaration(Visit, TIntermGlobalQualifierDeclaration *) override
    {
        return false;
    }

    void visitSymbol(TIntermSymbol *node) override
    {
        const TVariable &variable = node->variable();
        if (variable.symbolType() == SymbolType::UserDefined &&
            IsFragmentInput(variable.getType().getQualifier()) && CanMove(variable.getType()))
        {
            mInputs[variable.uniqueId().get()] = &variable;
        }
    }

    bool visitBinary(Visit, TIntermBinary *node) override
    {
        if (node->isAssignment() || node->getOp() == EOpInitialize)
        {
            const TVariable *target = FindRootVariable(node->getLeft());
            feed(target->uniqueId().get(), Reads(node->getRight()));
        }
        return true;
    }

    bool visitFunctionDefinition(Visit, TIntermFunctionDefinition *node) override
    {
        mFunction = node->getFunction()->uniqueId().get();
        return true;
    }

    bool visitBranch(Visit, TIntermBranch *node) override
    {
        if (node->getFlowOp() == EOpReturn && node->getExpression() != nullptr)
        {
            feed(mFunction, Reads(node->getExpression()));
        }
        return true;
    }

    bool visitAggregate(Visit, TIntermAggregate *node) override
    {
        const TIntermSequence &arguments = *node->getSequence();
        bool sampled = false;
        for (TIntermNode *argument : arguments)
        {
            sampled = sampled || isSampler(argument);
        }
        if (sampled)
        {
            for (TIntermNode *argument : arguments)
            {
                if (!isSampler(argument))
                {
                    const std::set<int> reads = Reads(argument);
                    mCoordinates.insert(reads.begin(), reads.end());
                }
            }
        }
        if (node->getOp() == EOpCallFunctionInAST)
        {
            const TFunction *function = node->getFunction();
            for (size_t i = 0; i < arguments.size(); ++i)
            {
                const TVariable *parameter = function->getParam(i);
                feed(parameter->uniqueId().get(), Reads(arguments[i]));
                const TQualifier qualifier = parameter->getType().getQualifier();
                if (qualifier == EvqParamOut || qualifier == EvqParamInOut)
                {
                    const TVariable *target =
                        FindRootVariable(arguments[i]->getAsTyped());
                    feed(target->uniqueId().get(), {parameter->uniqueId().get()});
                }
            }
        }
        else if (node->getFunction() != nullptr)
        {
            // modf, frexp and the like write an argument from the others.
            const TFunction *function = node->getFunction();
            const std::set<int> reads = Reads(node);
            for (size_t i = 0; i < function->getParamCount(); ++i)
            {
                const TQualifier qualifier = function->getParam(i)->getType().getQualifier();
                if (qualifier == EvqParamOut || qualifier == EvqParamInOut)
                {
                    feed(FindRootVariable(arguments[i]->getAsTyped())->uniqueId().get(), reads);
                }
            }
        }
        return true;
    }

    // The varyings to move: read, and not reaching any coordinate.
    std::vector<const TVariable *> movable() const
    {
        std::set<int> reached = mCoordinates;
        std::vector<int> pending(reached.begin(), reached.end());
        while (!pending.empty())
        {
            const int id = pending.back();
            pending.pop_back();
            const auto sources = mFeeds.find(id);
            if (sources == mFeeds.end())
            {
                continue;
            }
            for (int source : sources->second)
            {
                if (reached.insert(source).second)
                {
                    pending.push_back(source);
                }
            }
        }
        std::vector<const TVariable *> result;
        for (const auto &input : mInputs)
        {
            if (reached.count(input.first) == 0)
            {
                result.push_back(input.second);
            }
        }
        return result;
    }

    // gl_FragCoord takes a vector of its own in the packing of the varyings.
    bool noRoom(int maxVaryingVectors) const
    {
        return mStructInput || static_cast<int>(mInputVectors) >= maxVaryingVectors - 1;
    }

  private:
    static bool isSampler(TIntermNode *argument)
    {
        const TType &type = argument->getAsTyped()->getType();
        return IsSampler(type.getBasicType()) || type.isStructureContainingSamplers();
    }

    void feed(int target, const std::set<int> &sources)
    {
        mFeeds[target].insert(sources.begin(), sources.end());
    }

    std::map<int, std::set<int>> mFeeds;
    std::map<int, const TVariable *> mInputs;
    std::set<int> mCoordinates;
    unsigned int mInputVectors = 0;
    bool mStructInput          = false;
    int mFunction              = 0;
};

// Every read of a moved varying reads its moved copy instead.
class MoveTraverser : public TIntermTraverser
{
  public:
    explicit MoveTraverser(const std::map<int, const TVariable *> &copies)
        : TIntermTraverser(true, false, false), mCopies(copies)
    {}

    bool visitDeclaration(Visit, TIntermDeclaration *node) override
    {
        for (TIntermNode *declarator : *node->getSequence())
        {
            TIntermSymbol *symbol = declarator->getAsSymbolNode();
            if (symbol == nullptr || mCopies.count(symbol->uniqueId().get()) == 0)
            {
                return true;
            }
        }
        return false;
    }

    bool visitGlobalQualifierDeclaration(Visit, TIntermGlobalQualifierDeclaration *) override
    {
        return false;
    }

    void visitSymbol(TIntermSymbol *node) override
    {
        const auto copy = mCopies.find(node->uniqueId().get());
        if (copy != mCopies.end())
        {
            queueReplacement(new TIntermSymbol(copy->second), OriginalNode::IS_DROPPED);
        }
    }

  private:
    const std::map<int, const TVariable *> &mCopies;
};

TIntermTyped *Mul(TIntermTyped *left, TIntermTyped *right)
{
    const TOperator op = TIntermBinary::GetMulOpBasedOnOperands(left->getType(), right->getType());
    return new TIntermBinary(op, left, right);
}

TIntermTyped *Add(TIntermTyped *left, TIntermTyped *right)
{
    return new TIntermBinary(EOpAdd, left, right);
}

}  // namespace

}  // namespace sh

namespace mozilla
{

StealthInterpolatorNoiseScope::StealthInterpolatorNoiseScope(uint64_t seed) : mPrevious(sh::sSeed)
{
    sh::sSeed        = seed;
    sh::sLastApplied = false;
}

StealthInterpolatorNoiseScope::~StealthInterpolatorNoiseScope()
{
    sh::sSeed = mPrevious;
}

bool StealthInterpolatorNoiseApplied()
{
    return sh::sLastApplied;
}

}  // namespace mozilla

namespace sh
{

bool StealthInterpolatorNoise(TCompiler *compiler,
                              TIntermBlock *root,
                              TExtensionBehavior *extensionBehavior)
{
    if (sSeed == 0 || compiler->getShaderType() != GL_FRAGMENT_SHADER)
    {
        return true;
    }

    FlowTraverser flow;
    root->traverse(&flow);
    const ShBuiltInResources &resources = compiler->getResources();
    const std::vector<const TVariable *> moved = flow.movable();
    if (moved.empty() || flow.noRoom(resources.MaxVaryingVectors))
    {
        return true;
    }

    TSymbolTable &symbolTable = compiler->getSymbolTable();
    const int shaderVersion   = compiler->getShaderVersion();
    const TPrecision precision = resources.FragmentPrecisionHigh ? EbpHigh : EbpMedium;

    TIntermSequence declarations;
    TIntermSequence statements;

    // ex, ey = A * (4 * abs(fract(dot(gl_FragCoord.xy, d) + f) - 0.5) - 1)
    const TVariable *offsets[2];
    for (int axis = 0; axis < 2; ++axis)
    {
        const float angle  = 6.2831853f * Unit(sSeed, 3 * axis);
        const float period = 24.0f + 136.0f * Unit(sSeed, 3 * axis + 1);
        const float phase  = Unit(sSeed, 3 * axis + 2);
        const float direction[2] = {std::cos(angle) / period, std::sin(angle) / period};

        TIntermTyped *position = CreateSwizzle(
            ReferenceBuiltInVariable(ImmutableString("gl_FragCoord"), symbolTable, shaderVersion),
            0, 1);
        TIntermTyped *along = CreateBuiltInFunctionCallNode(
            "dot", {position, CreateVecNode(direction, 2, precision)}, symbolTable, shaderVersion);
        TIntermTyped *turn = CreateBuiltInUnaryFunctionCallNode(
            "fract", Add(along, CreateFloatNode(phase, precision)), symbolTable, shaderVersion);
        TIntermTyped *wave = CreateBuiltInUnaryFunctionCallNode(
            "abs", Add(turn, CreateFloatNode(-0.5f, precision)), symbolTable, shaderVersion);
        TIntermTyped *offset = Add(Mul(wave, CreateFloatNode(4.0f * kAmplitude, precision)),
                                   CreateFloatNode(-kAmplitude, precision));

        TIntermDeclaration *declaration = nullptr;
        offsets[axis] = DeclareTempVariable(&symbolTable, new TType(EbtFloat, precision), EvqGlobal,
                                            &declaration);
        declarations.push_back(declaration);
        statements.push_back(CreateTempAssignmentNode(offsets[axis], offset));
    }

    // dFdx and dFdy are looked up as of ESSL 3.00, where they need no extension:
    // the lookup for 1.00 finds nothing unless the page asked for
    // OES_standard_derivatives.
    constexpr int kDerivativesVersion = 300;

    std::map<int, const TVariable *> copies;
    std::vector<TIntermBinary *> moves;
    for (const TVariable *varying : moved)
    {
        TType *type = new TType(varying->getType());
        type->setInvariant(false);
        TIntermDeclaration *declaration = nullptr;
        const TVariable *copy =
            DeclareTempVariable(&symbolTable, type, EvqGlobal, &declaration);
        declarations.push_back(declaration);
        copies[varying->uniqueId().get()] = copy;

        TIntermTyped *dx = Mul(CreateBuiltInUnaryFunctionCallNode(
                                   "dFdx", new TIntermSymbol(varying), symbolTable,
                                   kDerivativesVersion),
                               CreateTempSymbolNode(offsets[0]));
        TIntermTyped *dy = Mul(CreateBuiltInUnaryFunctionCallNode(
                                   "dFdy", new TIntermSymbol(varying), symbolTable,
                                   kDerivativesVersion),
                               CreateTempSymbolNode(offsets[1]));
        moves.push_back(
            CreateTempAssignmentNode(copy, Add(new TIntermSymbol(varying), Add(dx, dy))));
    }

    // The reads are redirected before the statements that read the varyings
    // themselves exist.
    MoveTraverser move(copies);
    root->traverse(&move);
    if (!move.updateTree(compiler, root))
    {
        return false;
    }

    statements.insert(statements.end(), moves.begin(), moves.end());
    TIntermSequence *body = FindMainBody(root)->getSequence();
    body->insert(body->begin(), statements.begin(), statements.end());
    root->getSequence()->insert(root->getSequence()->begin(), declarations.begin(),
                                declarations.end());

    // ESSL 1.00 output has to ask for the derivatives; the page's own shader
    // gains nothing, its parse is over.
    if (shaderVersion == 100)
    {
        (*extensionBehavior)[TExtension::OES_standard_derivatives] = EBhEnable;
    }

    sLastApplied = true;
    return compiler->validateAST(root);
}

}  // namespace sh
