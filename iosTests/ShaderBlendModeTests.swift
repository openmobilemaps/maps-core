import Foundation
import MapCoreSharedModule
import Testing

@testable import MapCore

struct ShaderBlendModeTests {
    @Test
    func terrainPipelinesAreRegistered() {
        #if !targetEnvironment(simulator)
            for type: PipelineType in [.quadTessellatedDisplaced, .texturedPolygonTessellatedDisplacedShader] {
                let shader = BaseShader(shader: type)
                shader.setupProgram(nil)
                let original = shader.activePipeline
                #expect(original != nil)
                shader.terrainTessellationEnabled = true
                #expect(shader.activePipeline != nil)
                #expect(shader.activePipeline !== original)
                shader.terrainTessellationEnabled = false
                #expect(shader.activePipeline === original)
            }
            let mask = Pipeline(type: .quadTessellatedDisplaced, blendMode: .NORMAL, colorWriteMask: .none, terrainTessellation: true)
            #expect(MetalContext.current.pipelineLibrary.value(mask) != nil)
        #endif
    }

    // The semaphore publishes the worker's result before the main thread reads it.
    private final class Result: @unchecked Sendable {
        var mode: MCBlendMode = .NORMAL
    }

    @Test
    @MainActor
    func backgroundSetupObservesBlendModeImmediately() {
        let result = Result()
        let finished = DispatchSemaphore(value: 0)
        DispatchQueue.global()
            .async {
                let shader = PolygonGroupShader(isStriped: false)
                shader.setBlendMode(.SCREEN)
                result.mode = shader.blendMode
                finished.signal()
            }
        // Keep the main queue occupied: setup must not depend on a later main-queue callback.
        let completed = finished.wait(timeout: .now() + 5) == .success
        #expect(completed)
        if completed {
            #expect(result.mode == .SCREEN)
        }
    }
    @Test
    func backgroundBlendChangeSelectsNormalAndMaskPipelines() {
        let shader = PolygonGroupShader(isStriped: false)
        shader.setupProgram(nil)
        let original = shader.activePipeline
        shader.setupMaskProgram(nil)
        let originalMask = shader.activePipeline
        shader.finishMaskProgram()

        let worker = DispatchGroup()
        worker.enter()
        DispatchQueue.global()
            .async {
                shader.setBlendMode(.SCREEN)
                worker.leave()
            }
        worker.wait()
        #expect(shader.pipeline === original)
        #expect(shader.maskPipeline === originalMask)

        let expected = MetalContext.current.pipelineLibrary.value(Pipeline(type: shader.shader, blendMode: .SCREEN))
        #expect(shader.activePipeline === expected)
        #expect(shader.activePipeline !== original)
        shader.setupMaskProgram(nil)
        let expectedMask = MetalContext.current.pipelineLibrary.value(
            Pipeline(type: shader.shader, blendMode: .SCREEN, colorWriteMask: .none))
        #expect(shader.activePipeline === expectedMask)
        #expect(shader.activePipeline !== originalMask)
        shader.finishMaskProgram()
        #expect(shader.activePipeline === expected)
    }

    @Test
    func concurrentRequestsDoNotMutateRenderOwnedPipelines() {
        let shader = PolygonGroupShader(isStriped: false)
        shader.setupProgram(nil)
        let worker = DispatchGroup()
        worker.enter()
        DispatchQueue.global()
            .async {
                for i in 0..<1000 {
                    shader.setBlendMode(i.isMultiple(of: 2) ? .SCREEN : .MULTIPLY)
                }
                shader.setBlendMode(.DARKEN)
                worker.leave()
            }
        for _ in 0..<1000 {
            #expect(shader.activePipeline != nil)
        }
        worker.wait()
        let expected = MetalContext.current.pipelineLibrary.value(Pipeline(type: shader.shader, blendMode: .DARKEN))
        #expect(shader.activePipeline === expected)
    }
    @Test
    func blendChangeRetainsRenderSelectedPipelineType() {
        let shader = BaseShader(shader: .rasterShader)
        shader.preparePipeline(type: .alphaShader)
        shader.setBlendMode(.SCREEN)
        let expected = MetalContext.current.pipelineLibrary.value(Pipeline(type: .alphaShader, blendMode: .SCREEN))
        #expect(shader.activePipeline === expected)
        shader.setupMaskProgram(nil)
        shader.finishMaskProgram()
        #expect(shader.activePipeline === expected)
    }
}
