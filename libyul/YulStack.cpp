/*
	This file is part of solidity.

	solidity is free software: you can redistribute it and/or modify
	it under the terms of the GNU General Public License as published by
	the Free Software Foundation, either version 3 of the License, or
	(at your option) any later version.

	solidity is distributed in the hope that it will be useful,
	but WITHOUT ANY WARRANTY; without even the implied warranty of
	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
	GNU General Public License for more details.

	You should have received a copy of the GNU General Public License
	along with solidity.  If not, see <http://www.gnu.org/licenses/>.
*/
// SPDX-License-Identifier: GPL-3.0

#include <libyul/YulStack.h>

#include <libyul/AsmAnalysis.h>
#include <libyul/AsmAnalysisInfo.h>
#include <libyul/backends/evm/EthAssemblyAdapter.h>
#include <libyul/backends/evm/EVMCodeTransform.h>
#include <libyul/backends/evm/EVMDialect.h>
#include <libyul/backends/evm/EVMObjectCompiler.h>
#include <libyul/ObjectParser.h>
#include <libyul/optimiser/Semantics.h>
#include <libyul/optimiser/Suite.h>
#include <libevmasm/Assembly.h>
#include <libevmasm/Ethdebug.h>
#include <liblangutil/CodeSizeLimits.h>
#include <liblangutil/Scanner.h>
#include <liblangutil/SourceReferenceFormatter.h>

#include <boost/algorithm/string.hpp>

#include <map>
#include <optional>

using namespace solidity;
using namespace solidity::frontend;
using namespace solidity::yul;
using namespace solidity::langutil;
using namespace solidity::util;

namespace
{

void reportUnimplementedFeatureError(
	ErrorReporter& _errorReporter,
	UnimplementedFeatureError const& _error,
	std::string const& _sourceName
)
{
	yulAssert(_error.comment(), "Errors must include a message for the user.");
	if (_error.sourceLocation().sourceName)
		yulAssert(*_error.sourceLocation().sourceName == _sourceName);
	_errorReporter.unimplementedFeatureError(1920_error, _error.sourceLocation(), *_error.comment());
}

}

CharStream const& YulFrontend::charStream(std::string const& _sourceName) const
{
	yulAssert(m_charStream, "");
	yulAssert(m_charStream->name() == _sourceName, "");
	return *m_charStream;
}

std::shared_ptr<Object> YulFrontend::parse(std::string const& _sourceName, std::string const& _source)
{
	yulAssert(!m_charStream, "The source has already been parsed.");
	m_charStream = std::make_unique<CharStream>(_source, _sourceName);

	ErrorReporter errorReporter(m_errors);
	std::shared_ptr<Object> object;
	try
	{
		std::shared_ptr<Scanner> scanner = std::make_shared<Scanner>(*m_charStream);
		object = ObjectParser(errorReporter, EVMDialect::strictAssemblyForEVMObjects(m_evmVersion)).parse(scanner, false);
	}
	catch (UnimplementedFeatureError const& _error)
	{
		reportUnimplementedFeatureError(errorReporter, _error, _sourceName);
		return nullptr;
	}

	if (errorReporter.hasErrors())
		return nullptr;

	yulAssert(object, "");
	yulAssert(object->hasCode());
	return object;
}

std::optional<YulStack> YulFrontend::analyze(std::shared_ptr<Object> _object)
{
	yulAssert(m_charStream, "Only objects parsed from the source can be analyzed.");
	yulAssert(_object, "");

	ErrorReporter errorReporter(m_errors);
	if (!analyze(*_object, errorReporter))
		return std::nullopt;

	return YulStack(
		m_evmVersion,
		m_optimiserSettings,
		m_debugInfoSelection,
		m_soliditySourceProvider,
		m_objectOptimizer,
		m_charStream->name(),
		std::move(_object)
	);
}

std::optional<YulStack> YulFrontend::parseAndAnalyze(std::string const& _sourceName, std::string const& _source)
{
	std::shared_ptr<Object> object = parse(_sourceName, _source);
	if (!object)
		return std::nullopt;
	return analyze(std::move(object));
}

bool YulFrontend::analyze(Object& _object, ErrorReporter& _errorReporter)
{
	yulAssert(_object.hasCode());
	_object.analysisInfo = std::make_shared<AsmAnalysisInfo>();

	AsmAnalyzer analyzer(
		*_object.analysisInfo,
		_errorReporter,
		EVMDialect::strictAssemblyForEVMObjects(m_evmVersion),
		{},
		_object.summarizeStructure()
	);

	bool success = false;
	try
	{
		success = analyzer.analyze(_object.code()->root());
		for (auto& subNode: _object.subObjects)
			if (auto subObject = dynamic_cast<Object*>(subNode.get()))
				if (!analyze(*subObject, _errorReporter))
					success = false;
	}
	catch (UnimplementedFeatureError const& _error)
	{
		reportUnimplementedFeatureError(_errorReporter, _error, m_charStream->name());
		success = false;
	}

	return success;
}

YulStack::YulStack(
	langutil::EVMVersion _evmVersion,
	OptimiserSettings _optimiserSettings,
	DebugInfoSelection const& _debugInfoSelection,
	CharStreamProvider const* _soliditySourceProvider,
	std::shared_ptr<ObjectOptimizer> _objectOptimizer
):
	m_evmVersion(_evmVersion),
	m_optimiserSettings(std::move(_optimiserSettings)),
	m_debugInfoSelection(_debugInfoSelection),
	m_soliditySourceProvider(_soliditySourceProvider),
	m_objectOptimizer(_objectOptimizer ? std::move(_objectOptimizer) : std::make_shared<ObjectOptimizer>())
{
}

YulStack::YulStack(
	langutil::EVMVersion _evmVersion,
	OptimiserSettings _optimiserSettings,
	DebugInfoSelection const& _debugInfoSelection,
	CharStreamProvider const* _soliditySourceProvider,
	std::shared_ptr<ObjectOptimizer> _objectOptimizer,
	std::string _sourceName,
	std::shared_ptr<Object> _object
):
	m_evmVersion(_evmVersion),
	m_optimiserSettings(std::move(_optimiserSettings)),
	m_debugInfoSelection(_debugInfoSelection),
	m_soliditySourceProvider(_soliditySourceProvider),
	m_objectOptimizer(std::move(_objectOptimizer)),
	m_sourceName(std::move(_sourceName)),
	m_parserResult(std::move(_object))
{
	yulAssert(m_objectOptimizer);
	yulAssert(m_parserResult);
	yulAssert(m_parserResult->hasCode());
	yulAssert(m_parserResult->analysisInfo);
}

CharStream const& YulStack::charStream(std::string const& _sourceName) const
{
	yulAssert(m_frontend, "");
	return m_frontend->charStream(_sourceName);
}

bool YulStack::parseAndAnalyze(std::string const& _sourceName, std::string const& _source)
{
	yulAssert(!m_frontend && !m_parserResult, "The stack already holds an object.");

	auto frontend = std::make_shared<YulFrontend>(
		m_evmVersion,
		m_optimiserSettings,
		m_debugInfoSelection,
		m_soliditySourceProvider,
		m_objectOptimizer
	);
	std::optional<YulStack> stack = frontend->parseAndAnalyze(_sourceName, _source);
	m_frontend = frontend;
	m_errors = frontend->errors();
	if (!stack)
		return false;

	m_sourceName = _sourceName;
	m_parserResult = std::move(stack->m_parserResult);
	return true;
}

void YulStack::optimize(bool _viaSSACFG)
{
	yulAssert(m_parserResult, "Analysis was not successful.");
	yulAssert(m_parserResult->analysisInfo, "The object cannot be optimized anymore.");
	if (_viaSSACFG && m_optimiserSettings.runYulOptimiser)
		yulAssert(m_optimiserSettings.optimizeStackAllocation, "The SSA CFG code transform requires stack allocation.");

	try
	{
		if (
			!m_optimiserSettings.runYulOptimiser &&
			yul::MSizeFinder::containsMSize(*m_parserResult)
		)
			return;

		using Pipeline = OptimiserSettings::YulOptimiserSequence::Pipeline;
		Pipeline const pipeline = _viaSSACFG ? Pipeline::SSACFG : Pipeline::IR;
		auto [optimizeStackAllocation, yulOptimiserSteps, yulOptimiserCleanupSteps] = [&]() -> std::tuple<bool, std::string, std::string>
		{
			if (!m_optimiserSettings.runYulOptimiser)
			{
				// Yul optimizer disabled, but empty sequence (:) explicitly provided
				if (OptimiserSuite::isEmptyOptimizerSequence(m_optimiserSettings.yulOptimiserSequence.toString(pipeline)))
					return std::make_tuple(true, "", "");
				// Yul optimizer disabled, and no sequence explicitly provided (assumes default sequence)
				else
				{
					yulAssert(m_optimiserSettings.yulOptimiserSequence.isDefault(pipeline));
					// Defaults are the minimum necessary to avoid running into "Stack too deep" constantly.
					return std::make_tuple(true, "u", "");
				}
			}
			return std::make_tuple(
				m_optimiserSettings.optimizeStackAllocation,
				std::string(m_optimiserSettings.yulOptimiserSequence.steps(pipeline)),
				std::string(m_optimiserSettings.yulOptimiserSequence.cleanupSteps(pipeline))
			);
		}();

		solAssert(m_objectOptimizer);
		m_objectOptimizer->optimize(
			*m_parserResult,
			ObjectOptimizer::Settings{
				m_evmVersion,
				optimizeStackAllocation,
				yulOptimiserSteps,
				yulOptimiserCleanupSteps,
				m_optimiserSettings.expectedExecutionsPerDeployment,
				_viaSSACFG
			}
		);

		// Optimizer does not maintain correct native source locations in the AST.
		// We can work around it by regenerating the AST from scratch from optimized IR.
		reparse();
	}
	catch (UnimplementedFeatureError const& _error)
	{
		// The object may have been partially transformed and its analysis no longer matches it.
		m_parserResult->analysisInfo = nullptr;
		ErrorReporter errorReporter(m_errors);
		reportUnimplementedFeatureError(errorReporter, _error, m_sourceName);
	}
}

void YulStack::compileEVM(AbstractAssembly& _assembly, bool _optimize, bool _viaSSACFG) const
{
	EVMObjectCompiler::compile(*m_parserResult, _assembly, _optimize, _viaSSACFG);
}

void YulStack::reparse()
{
	yulAssert(m_parserResult);

	// NOTE: it is important for the source printed here to exactly match what the compiler will
	// eventually output to the user. In particular, debug info must be exactly the same.
	// Otherwise source locations will be off.
	std::string source = print();

	YulFrontend frontend(
		m_evmVersion,
		m_optimiserSettings,
		m_debugInfoSelection,
		m_soliditySourceProvider,
		m_objectOptimizer
	);
	std::optional<YulStack> cleanStack = frontend.parseAndAnalyze(m_sourceName, source);
	yulAssert(
		cleanStack,
		source + "\n\n"
		"Invalid IR generated:\n" +
		SourceReferenceFormatter::formatErrorInformation(frontend.errors(), frontend) + "\n"
	);

	m_parserResult = std::move(cleanStack->m_parserResult);

	// NOTE: We keep the errors, even though they no longer match the object, because it's the
	// original source that matters to the user. Optimized code may have different locations
	// and fewer warnings.
}

MachineAssemblyObject YulStack::assemble(Machine _machine, bool _viaSSACFG)
{

	switch (_machine)
	{
	case Machine::EVM:
		return assembleWithDeployed({}, _viaSSACFG).first;
	}
	unreachable();
}

std::pair<MachineAssemblyObject, MachineAssemblyObject>
YulStack::assembleWithDeployed(std::optional<std::string_view> _deployName, bool _viaSSACFG)
{
	auto [creationAssembly, deployedAssembly] = assembleEVMWithDeployed(_deployName, _viaSSACFG);
	if (!creationAssembly)
	{
		yulAssert(!deployedAssembly);
		return {MachineAssemblyObject{}, MachineAssemblyObject{}};
	}

	MachineAssemblyObject creationObject;
	MachineAssemblyObject deployedObject;
	std::map<std::string, unsigned> const yulSourceIndices{{m_sourceName, 0}};
	// ETHDebug preserves the Solidity source IDs carried by each object's @use-src annotation.
	auto const buildEthdebugSourceIndices = [&](Object const& _object) {
		std::map<std::string, unsigned> sourceIndices;
		if (_object.debugData && _object.debugData->sourceNames.has_value())
			for (auto const& [sourceIndex, sourceName]: *_object.debugData->sourceNames)
				sourceIndices.emplace(*sourceName, sourceIndex);
		else
			sourceIndices = yulSourceIndices;
		return sourceIndices;
	};
	try
	{
		creationObject.bytecode = std::make_shared<evmasm::LinkerObject>(creationAssembly->assemble());
		yulAssert(creationObject.bytecode->immutableReferences.empty(), "Leftover immutables.");
		creationObject.assembly = creationAssembly;
		creationObject.sourceMappings = std::make_unique<std::string>();
		*creationObject.sourceMappings = evmasm::AssemblyItem::computeSourceMapping(
			creationAssembly->items(),
			yulSourceIndices
		);
		if (debugInfoSelection().ethdebug)
			creationObject.ethdebug = evmasm::ethdebug::program(
				creationObject.assembly->name(),
				0,
				*creationObject.assembly,
				*creationObject.bytecode,
				buildEthdebugSourceIndices(*m_parserResult)
			);

		if (deployedAssembly)
		{
			deployedObject.bytecode = std::make_shared<evmasm::LinkerObject>(deployedAssembly->assemble());
			deployedObject.assembly = deployedAssembly;
			if (debugInfoSelection().ethdebug)
			{
				Object const& deployedYulObject = dynamic_cast<Object const&>(*m_parserResult->subObjects.at(
					m_parserResult->subIndexByName.at(deployedAssembly->name())
				));
				deployedObject.ethdebug = evmasm::ethdebug::program(
					deployedObject.assembly->name(),
					0,
					*deployedObject.assembly,
					*deployedObject.bytecode,
					buildEthdebugSourceIndices(deployedYulObject)
				);
			}
			deployedObject.sourceMappings = std::make_unique<std::string>(
				evmasm::AssemblyItem::computeSourceMapping(
					deployedAssembly->items(),
					yulSourceIndices
				)
			);
		}
	}
	catch (Error const& _error)
	{
		ErrorReporter(m_errors).codeGenerationError(_error);
		return {MachineAssemblyObject{}, MachineAssemblyObject{}};
	}
	catch (UnimplementedFeatureError const& _error)
	{
		ErrorReporter errorReporter(m_errors);
		reportUnimplementedFeatureError(errorReporter, _error, m_sourceName);
		return {MachineAssemblyObject{}, MachineAssemblyObject{}};
	}

	yulAssert(creationObject.bytecode);

	ErrorReporter errorReporter(m_errors);
	langutil::checkCodeSizeLimits(
		errorReporter,
		m_evmVersion,
		SourceLocation{-1, -1, std::make_shared<std::string>(m_sourceName)},
		"Yul object",
		creationObject.bytecode->bytecode.size(),
		deployedObject.bytecode ? deployedObject.bytecode->bytecode.size() : 0
	);

	return {std::move(creationObject), std::move(deployedObject)};
}

std::pair<std::shared_ptr<evmasm::Assembly>, std::shared_ptr<evmasm::Assembly>>
YulStack::assembleEVMWithDeployed(std::optional<std::string_view> _deployName, bool _viaSSACFG)
{
	yulAssert(m_parserResult, "Analysis was not successful.");
	yulAssert(m_parserResult->analysisInfo, "The object cannot be compiled because its optimization failed.");

	evmasm::Assembly assembly(m_evmVersion, true, {});
	EthAssemblyAdapter adapter(assembly);

	// NOTE: We always need stack optimization when Yul optimizer is disabled (unless code contains
	// msize). It being disabled just means that we don't use the full step sequence. We still run
	// it with the minimal steps required to avoid "stack too deep".
	bool optimize = m_optimiserSettings.optimizeStackAllocation || (
		!m_optimiserSettings.runYulOptimiser &&
		!yul::MSizeFinder::containsMSize(*m_parserResult)
	);
	try
	{
		compileEVM(adapter, optimize, _viaSSACFG);

		evmasm::Assembly::OptimiserSettings optimiserSettings = evmasm::Assembly::OptimiserSettings::translateSettings(m_optimiserSettings);
		// The SSA CFG code transform is used under the same condition.
		optimiserSettings.computeShiftedMasks = optimize && _viaSSACFG;
		assembly.optimise(optimiserSettings);

		std::optional<evmasm::SubAssemblyID> subIndex;

		// Pick matching assembly if name was given
		if (_deployName.has_value())
		{
			for (size_t i = 0; i < assembly.numSubs(); i++)
				if (assembly.sub({i}).name() == _deployName)
				{
					subIndex = {i};
					break;
				}

			solAssert(subIndex.has_value(), "Failed to find object to be deployed.");
		}
		// Otherwise use heuristic: If there is a single sub-assembly, this is likely the object to be deployed.
		else if (assembly.numSubs() == 1)
			subIndex = {0};

		if (subIndex.has_value())
		{
			evmasm::Assembly& runtimeAssembly = assembly.sub(*subIndex);
			return {std::make_shared<evmasm::Assembly>(assembly), std::make_shared<evmasm::Assembly>(runtimeAssembly)};
		}
	}
	catch (Error const& _error)
	{
		ErrorReporter(m_errors).codeGenerationError(_error);
		return {nullptr, nullptr};
	}
	catch (UnimplementedFeatureError const& _error)
	{
		ErrorReporter errorReporter(m_errors);
		reportUnimplementedFeatureError(errorReporter, _error, m_sourceName);
		return {nullptr, nullptr};
	}

	return {std::make_shared<evmasm::Assembly>(assembly), nullptr};
}

std::string YulStack::print() const
{
	yulAssert(m_parserResult, "Analysis was not successful.");
	return (m_debugInfoSelection.ethdebug ? "/// ethdebug: enabled\n" : "") + m_parserResult->toString(
		m_debugInfoSelection,
		m_soliditySourceProvider
	) + "\n";
}

Json YulStack::astJson() const
{
	yulAssert(m_parserResult, "Analysis was not successful.");
	return  m_parserResult->toJson();
}

std::shared_ptr<Object> YulStack::parserResult() const
{
	yulAssert(m_parserResult, "Analysis was not successful.");
	return m_parserResult;
}

Dialect const& YulStack::dialect() const
{
	yulAssert(m_parserResult, "Analysis was not successful.");
	yulAssert(m_parserResult->dialect());
	return *m_parserResult->dialect();
}
