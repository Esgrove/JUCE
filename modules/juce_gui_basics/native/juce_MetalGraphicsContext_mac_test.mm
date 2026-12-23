/*
  ==============================================================================

   This file is part of the JUCE framework.
   Copyright (c) Raw Material Software Limited

   JUCE is an open source framework subject to commercial or open source
   licensing.

   By downloading, installing, or using the JUCE framework, or combining the
   JUCE framework with any other source code, object code, content or any other
   copyrightable work, you agree to the terms of the JUCE End User Licence
   Agreement, and all incorporated terms including the JUCE Privacy Policy and
   the JUCE Website Terms of Service, as applicable, which will bind you. If you
   do not agree to the terms of these agreements, we will not license the JUCE
   framework to you, and you must discontinue the installation or download
   process and cease use of the JUCE framework.

   JUCE End User Licence Agreement: https://juce.com/legal/juce-9-licence/
   JUCE Privacy Policy: https://juce.com/juce-privacy-policy
   JUCE Website Terms of Service: https://juce.com/juce-website-terms-of-service/

   Or:

   You may also use this code under the terms of the AGPLv3:
   https://www.gnu.org/licenses/agpl-3.0.en.html

   THE JUCE FRAMEWORK IS PROVIDED "AS IS" WITHOUT ANY WARRANTY, AND ALL
   WARRANTIES, WHETHER EXPRESSED OR IMPLIED, INCLUDING WARRANTY OF
   MERCHANTABILITY OR FITNESS FOR A PARTICULAR PURPOSE, ARE DISCLAIMED.

  ==============================================================================
*/


namespace juce
{

class MetalLayerRendererTest final : public UnitTest
{
public:
    MetalLayerRendererTest()
        : UnitTest ("MetalLayerRenderer", UnitTestCategories::gui) {}

    void runTest() override
    {
        const ObjCObjectHandle<id<MTLDevice>> device { MTLCreateSystemDefaultDevice() };

        if (device.get() == nil)
        {
            logMessage ("There's no Metal device, skipping the tests");
            return;
        }

        beginTest ("A visible window keeps painting");
        // This also creates the resources that all renderers share, so that the timing below doesn't include that
        const auto visibleLayer = makeLayer ([[CAMetalLayer alloc] init], device.get());
        auto visibleRenderer = MetalLayerRenderer::create();
        expect (drawFrames (*visibleRenderer, visibleLayer.get(), numFramesInFlight + 1, 10000));

        beginTest ("A window keeps painting before, during and after a live resize");
        {
            for (const auto liveResize : { false, true, false })
                expect (drawFrames (*visibleRenderer, visibleLayer.get(), 10, timeoutMs, liveResize));
        }

        beginTest ("A window without a drawable keeps painting");
        {
            const ScopedHiddenWindows hidden;
            const auto layer = makeLayer (HiddenWindowLayer::create(), device.get());
            auto renderer = MetalLayerRenderer::create();

            expect (drawFrames (*renderer, layer.get(), 10));
        }

        beginTest ("A window without a drawable doesn't hold up another window");
        {
            const ScopedHiddenWindows hidden;
            const auto layer = makeLayer (HiddenWindowLayer::create(), device.get());
            auto renderer = MetalLayerRenderer::create();

            expect (drawFrames (*renderer, layer.get(), numFramesInFlight));
            Thread::sleep (50);
            expect (drawFrames (*visibleRenderer, visibleLayer.get(), 10));
        }

        beginTest ("A window without a drawable closes straight away");
        {
            const ScopedHiddenWindows hidden;
            const auto layer = makeLayer (HiddenWindowLayer::create(), device.get());
            auto renderer = MetalLayerRenderer::create();

            expect (drawFrames (*renderer, layer.get(), numFramesInFlight));
            Thread::sleep (50);

            const auto start = Time::getMillisecondCounter();
            renderer.reset();
            expectLessThan ((int) (Time::getMillisecondCounter() - start), timeoutMs);
        }

        beginTest ("A window stops waiting when it gets a drawable");
        {
            const auto layer = makeLayer (HiddenWindowLayer::create(), device.get());
            auto renderer = MetalLayerRenderer::create();

            {
                const ScopedHiddenWindows hidden;
                expect (drawFrames (*renderer, layer.get(), numFramesInFlight));
                Thread::sleep (50);
                expect (renderer->isWaitingForDrawable());
            }

            const auto start = Time::getMillisecondCounter();

            while (renderer->isWaitingForDrawable() && Time::getMillisecondCounter() - start < (uint32) timeoutMs)
                Thread::sleep (1);

            expect (! renderer->isWaitingForDrawable());
        }
    }

private:
    static constexpr int nextDrawableTimeoutMs = 1000;
    static constexpr int timeoutMs = nextDrawableTimeoutMs / 2;
    static constexpr int numFramesInFlight = 3;
    static constexpr int layerSize = 16;

    static inline std::atomic<bool> windowsHidden { false };

    struct ScopedHiddenWindows
    {
        ScopedHiddenWindows()  { windowsHidden = true; }
        ~ScopedHiddenWindows() { windowsHidden = false; }

        JUCE_DECLARE_NON_COPYABLE (ScopedHiddenWindows)
    };

    /*  Waits for a drawable in the same way as the layer of a window that the window server doesn't show. A layer
        that isn't in a window always gets a drawable after a refresh.
    */
    struct HiddenWindowLayer final : public ObjCClass<CAMetalLayer>
    {
        static CAMetalLayer* create()
        {
            static HiddenWindowLayer cls;
            return [[cls.cls alloc] init];
        }

    private:
        HiddenWindowLayer()
            : ObjCClass ("JuceHiddenWindowLayer_")
        {
            addMethod (@selector (nextDrawable), [] (id self, SEL) -> id<CAMetalDrawable>
            {
                for (int i = 0; i < nextDrawableTimeoutMs && windowsHidden; ++i)
                    Thread::sleep (1);

                return sendSuperclassMessage<id<CAMetalDrawable>> (self, @selector (nextDrawable));
            });

            registerClass();
        }
    };

    static ObjCObjectHandle<CAMetalLayer*> makeLayer (CAMetalLayer* layer, id<MTLDevice> device)
    {
        layer.device = device;
        layer.pixelFormat = MTLPixelFormatBGRA8Unorm;
        layer.framebufferOnly = NO;
        layer.bounds = CGRectMake (0, 0, layerSize, layerSize);

        return ObjCObjectHandle<CAMetalLayer*> { layer };
    }

    static bool drawFrame (MetalLayerRenderer& renderer, CAMetalLayer* layer, bool liveResize)
    {
        const Rectangle<int> bounds { layerSize, layerSize };

        const auto paint = [&] (LowLevelGraphicsContext& context)
        {
            context.setFill (Colours::red);
            context.fillRect (bounds, false);
        };

        return renderer.drawRectangleList (layer, 1.0f, paint, bounds.toFloat(), liveResize, true).isEmpty();
    }

    /*  Returns false if the renderer can't take all the frames in time, because earlier ones don't complete. */
    static bool drawFrames (MetalLayerRenderer& renderer,
                            CAMetalLayer* layer,
                            int numFrames,
                            int maxMs = timeoutMs,
                            bool liveResize = false)
    {
        const auto start = Time::getMillisecondCounter();

        for (int i = 0; i < numFrames;)
        {
            if (drawFrame (renderer, layer, liveResize))
                ++i;
            else if (Time::getMillisecondCounter() - start > (uint32) maxMs)
                return false;
            else
                Thread::sleep (1);
        }

        return true;
    }
};

static MetalLayerRendererTest metalLayerRendererTest;

} // namespace juce
