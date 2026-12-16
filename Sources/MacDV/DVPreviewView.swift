import AVFoundation
import AppKit
import CoreMedia
import QuartzCore
import VideoToolbox

final class DVPreviewView: NSView {
    private static let registerDecodersOnce: Void = {
        VTRegisterProfessionalVideoWorkflowVideoDecoders()
    }()

    private var cachedFormat: CMVideoFormatDescription?
    private var cachedIsPAL: Bool?
    private var cachedIs16x9: Bool?
    private var frameCounter: Int64 = 0

    override init(frame frameRect: NSRect) {
        _ = DVPreviewView.registerDecodersOnce
        super.init(frame: frameRect)
        wantsLayer = true
        layerContentsRedrawPolicy = .duringViewResize
        configureLayer()
    }

    @available(*, unavailable)
    required init?(coder: NSCoder) {
        fatalError("init(coder:) has not been implemented")
    }

    override func makeBackingLayer() -> CALayer {
        let l = AVSampleBufferDisplayLayer()
        l.videoGravity = .resizeAspect
        l.backgroundColor = CGColor.black
        return l
    }

    private func configureLayer() {
        if let displayLayer = layer as? AVSampleBufferDisplayLayer {
            displayLayer.videoGravity = .resizeAspect
            displayLayer.backgroundColor = CGColor.black
        }
    }

    private var displayLayer: AVSampleBufferDisplayLayer? {
        layer as? AVSampleBufferDisplayLayer
    }

    func reset() {
        frameCounter = 0
        guard let dl = displayLayer else { return }
        if #available(macOS 14.0, *) {
            dl.sampleBufferRenderer.flush(removingDisplayedImage: true, completionHandler: nil)
        } else {
            dl.flushAndRemoveImage()
        }
    }

    func enqueueDVFrame(_ data: Data, isPAL: Bool, is16x9: Bool) {
        guard let dl = displayLayer else { return }

        if #available(macOS 14.0, *) {
            if dl.sampleBufferRenderer.status == .failed {
                dl.sampleBufferRenderer.flush()
            }
        } else {
            if dl.status == .failed {
                dl.flush()
            }
        }

        guard let fmt = formatDescription(isPAL: isPAL, is16x9: is16x9) else { return }

        let len = data.count
        var blockBuffer: CMBlockBuffer?
        var status = CMBlockBufferCreateWithMemoryBlock(
            allocator: kCFAllocatorDefault,
            memoryBlock: nil,
            blockLength: len,
            blockAllocator: kCFAllocatorDefault,
            customBlockSource: nil,
            offsetToData: 0,
            dataLength: len,
            flags: 0,
            blockBufferOut: &blockBuffer
        )
        guard status == kCMBlockBufferNoErr, let blockBuf = blockBuffer else { return }

        status = CMBlockBufferAssureBlockMemory(blockBuf)
        guard status == kCMBlockBufferNoErr else { return }

        status = data.withUnsafeBytes { raw in
            guard let base = raw.baseAddress else { return kCMBlockBufferBadOffsetParameterErr }
            return CMBlockBufferReplaceDataBytes(
                with: base,
                blockBuffer: blockBuf,
                offsetIntoDestination: 0,
                dataLength: len
            )
        }
        guard status == kCMBlockBufferNoErr else { return }

        let timescale: Int32 = isPAL ? 25 : 30
        var timing = CMSampleTimingInfo(
            duration: CMTime(value: 1, timescale: timescale),
            presentationTimeStamp: CMTime(value: frameCounter, timescale: timescale),
            decodeTimeStamp: .invalid
        )
        frameCounter += 1

        var sampleSize = len
        var sampleBuffer: CMSampleBuffer?
        let sbStatus = CMSampleBufferCreateReady(
            allocator: kCFAllocatorDefault,
            dataBuffer: blockBuf,
            formatDescription: fmt,
            sampleCount: 1,
            sampleTimingEntryCount: 1,
            sampleTimingArray: &timing,
            sampleSizeEntryCount: 1,
            sampleSizeArray: &sampleSize,
            sampleBufferOut: &sampleBuffer
        )
        guard sbStatus == noErr, let sb = sampleBuffer else { return }

        if let attachments = CMSampleBufferGetSampleAttachmentsArray(sb, createIfNecessary: true) {
            let dict = unsafeBitCast(CFArrayGetValueAtIndex(attachments, 0), to: CFMutableDictionary.self)
            CFDictionarySetValue(
                dict,
                Unmanaged.passUnretained(kCMSampleAttachmentKey_DisplayImmediately).toOpaque(),
                Unmanaged.passUnretained(kCFBooleanTrue).toOpaque()
            )
        }

        if #available(macOS 14.0, *) {
            dl.sampleBufferRenderer.enqueue(sb)
        } else {
            dl.enqueue(sb)
        }
    }

    private func formatDescription(isPAL: Bool, is16x9: Bool) -> CMVideoFormatDescription? {
        if let existing = cachedFormat, cachedIsPAL == isPAL, cachedIs16x9 == is16x9 {
            return existing
        }

        let codec: CMVideoCodecType = isPAL ? kCMVideoCodecType_DVCPAL : kCMVideoCodecType_DVCNTSC
        let height: Int32 = isPAL ? 576 : 480
        let par: (Int, Int) = isPAL
            ? (is16x9 ? (118, 81) : (59, 54))
            : (is16x9 ? (40, 33) : (10, 11))

        let extensions: [CFString: Any] = [
            kCMFormatDescriptionExtension_PixelAspectRatio: [
                kCMFormatDescriptionKey_PixelAspectRatioHorizontalSpacing: par.0,
                kCMFormatDescriptionKey_PixelAspectRatioVerticalSpacing: par.1,
            ],
        ]

        var desc: CMVideoFormatDescription?
        let err = CMVideoFormatDescriptionCreate(
            allocator: kCFAllocatorDefault,
            codecType: codec,
            width: 720,
            height: height,
            extensions: extensions as CFDictionary,
            formatDescriptionOut: &desc
        )
        guard err == noErr, let created = desc else { return nil }
        cachedFormat = created
        cachedIsPAL = isPAL
        cachedIs16x9 = is16x9
        return created
    }
}
