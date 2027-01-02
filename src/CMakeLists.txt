add_library(montage_engine STATIC
  core/Model.h core/Model.cpp
  core/MediaLog.h core/MediaLog.cpp
  core/Cdl.h core/Cdl.cpp
  core/AdaptiveHdrMetadata.h core/AdaptiveHdrMetadata.cpp
  core/Ale.h core/Ale.cpp
  core/Ucs.h core/Ucs.cpp
  core/KeyframeEdit.h core/KeyframeEdit.cpp
  core/MaskPath.h core/MaskPath.cpp
  core/ShapeContents.h core/ShapeContents.cpp
  core/ColorWarp.h core/ColorWarp.cpp
  core/LinearSolve.h core/LinearSolve.cpp
  core/StageTimes.h core/StageTimes.cpp
  core/ObjectMask.h core/ObjectMask.cpp
  core/VisualIndex.h core/VisualIndex.cpp
  core/StoredAnalysis.h core/StoredAnalysis.cpp
  core/StarterPack.h core/StarterPack.cpp
  core/AutoTag.h core/AutoTag.cpp
  core/Transcript.h core/Transcript.cpp
  core/Captions.h core/Captions.cpp
  core/CaptionFormats.cpp
  core/Cea708.h core/Cea708.cpp
  core/Teletext.h core/Teletext.cpp
  core/CaptionTools.h core/CaptionTools.cpp
  core/SdhCaptions.h core/SdhCaptions.cpp
  core/TranscriptEdit.h core/TranscriptEdit.cpp
  core/Slate.h core/Slate.cpp
  core/Chapters.h core/Chapters.cpp
  core/ChapterSuggest.h core/ChapterSuggest.cpp
  core/TextStats.h core/TextStats.cpp
  core/Automation.h core/Automation.cpp
  core/MarkerList.h core/MarkerList.cpp
  core/ReviewPage.h core/ReviewPage.cpp
  core/EffectPresets.h core/EffectPresets.cpp
  core/ScriptCut.h core/ScriptCut.cpp
  core/Cfb.h core/Cfb.cpp
  core/Zip.h core/Zip.cpp
  core/Xlsx.h core/Xlsx.cpp
  core/Paperwork.h core/Paperwork.cpp
  core/G2p.h core/G2p.cpp
  core/Checkerboard.h core/Checkerboard.cpp
  core/CrashReport.h core/CrashReport.cpp core/ThreadStacks.h core/ThreadStacks.cpp
  core/StartupTimes.h core/StartupTimes.cpp
  core/Bleep.h core/Bleep.cpp
  core/FaceIndex.h core/FaceIndex.cpp
  core/Aaf.h core/Aaf.cpp core/AafMetaDictionary.inc
  core/AafImport.h core/AafImport.cpp
  core/AvidBin.h core/AvidBin.cpp
  core/AvidMediaIndex.h core/AvidMediaIndex.cpp
  core/AvidBinImport.h core/AvidBinImport.cpp
  core/FilmCount.h core/FilmCount.cpp
  core/Surround.h core/Surround.cpp
  core/Ambisonics.h core/Ambisonics.cpp
  media/SpatialAudio.h media/SpatialAudio.cpp
  core/Effects.h core/Effects.cpp
  core/EditOps.h core/EditOps.cpp
  core/TimelineCompare.h core/TimelineCompare.cpp
  core/VersionCompare.h core/VersionCompare.cpp
  core/ProjectMerge.h core/ProjectMerge.cpp
  core/Reconform.h core/Reconform.cpp
  core/Adr.h core/Adr.cpp
  core/TakeLanes.h core/TakeLanes.cpp
  core/TrackGroups.h core/TrackGroups.cpp
  core/Provenance.h core/Provenance.cpp
  core/LensProfile.h core/LensProfile.cpp
  core/AudioDescription.h core/AudioDescription.cpp
  core/MergeClips.h core/MergeClips.cpp
  core/ClipAnimation.h core/ClipAnimation.cpp
  core/GradeVersions.h core/GradeVersions.cpp
  core/GradeGraph.h core/GradeGraph.cpp
  core/CompositeGraph.h core/CompositeGraph.cpp
  core/ShaderProgram.h core/ShaderProgram.cpp
  core/AudioChannels.h core/AudioChannels.cpp
  core/TranscriptCorrect.h core/TranscriptCorrect.cpp
  core/SpellCheck.h core/SpellCheck.cpp
  core/ColorGroups.h core/ColorGroups.cpp
  core/Interpretation.h core/Interpretation.cpp
  core/Numbers.h core/Numbers.cpp
  core/SpokenSearch.h core/SpokenSearch.cpp
  core/OnScreenText.h core/OnScreenText.cpp
  core/ImportBuilder.h core/InterchangeImport.cpp core/FcpXml.cpp
  core/Multicam.h core/Multicam.cpp
  core/History.h core/History.cpp
  core/WorkCount.h core/WorkCount.cpp
  core/ResourceUse.h core/ResourceUse.cpp
  core/ProjectIO.h core/ProjectIO.cpp
  core/ProjectState.h core/ProjectState.cpp
  core/ProjectCompat.h core/ProjectCompat.cpp
  core/ProjectLock.h core/ProjectLock.cpp
  core/Production.h core/Production.cpp
  core/GraphicsTemplate.h core/GraphicsTemplate.cpp
  core/MidiMaps.h core/MidiMaps.cpp
  core/Preferences.h core/Preferences.cpp
  core/Folders.h core/Folders.cpp
  core/ProposedEdit.h core/ProposedEdit.cpp
  core/Recipe.h core/Recipe.cpp
  core/IdeaGenerator.h core/IdeaGenerator.cpp
  core/ProjectTemplates.h core/ProjectTemplates.cpp
  core/SimpleStory.h core/SimpleStory.cpp
  core/Storyboard.h core/Storyboard.cpp
  automation/ScriptHost.h automation/ScriptHost.cpp
  automation/PythonHost.h automation/PythonHost.cpp
  automation/ScriptPanel.h automation/ScriptPanel.cpp
  core/Interchange.h core/Interchange.cpp
  core/InterchangeCurves.h core/InterchangeCurves.cpp
  core/DawProject.h core/DawProject.cpp
  automation/McpServer.h automation/McpServer.cpp
  media/Image.h media/Image.cpp
  media/YcbcrExact.h media/YcbcrExact.cpp
  media/Decoder.h media/Decoder.cpp
  media/PacketUse.h media/PacketUse.cpp
  media/FrameTiming.h media/FrameTiming.cpp
  media/DeepImage.h media/DeepImage.cpp
  media/Model3D.h media/Model3D.cpp media/OpenPbr.h
  media/Usd.h media/Usd.cpp media/UsdModel.cpp media/Splats.h media/Splats.cpp
  media/Exr.h media/Exr.cpp
  media/Jxl.h media/Jxl.cpp
  media/Av2.h media/Av2.cpp
  media/CodecSupport.h media/CodecSupport.cpp
  media/JpegXs.h media/JpegXs.cpp
  media/Vector.h media/Vector.cpp media/LottieDocument.h media/LottieDocument.cpp media/VectorLayers.h media/VectorLayers.cpp
  media/Pdf.h media/Pdf.cpp
  media/CameraRaw.h media/CameraRaw.cpp
  media/DngOpcodes.h media/DngOpcodes.cpp
  media/ProResRaw.h media/ProResRaw.cpp
  media/ProResEncoder.h media/ProResEncoder.cpp
  media/Lzma.h media/Lzma.cpp
  media/DpxHeader.h media/DpxHeader.cpp
  media/Mlv.h media/Mlv.cpp
  media/SuperScale.h media/SuperScale.cpp
  media/MotionDeblur.h media/MotionDeblur.cpp
  media/LearnedEffect.h media/LearnedEffect.cpp
  media/Faces.h media/Faces.cpp
  media/FaceMesh.h media/FaceMesh.cpp
  media/FaceMotion.h media/FaceMotion.cpp
  media/FaceTracks.h media/FaceTracks.cpp
  media/DepthMap.h media/DepthMap.cpp
  media/Matting.h media/Matting.cpp
  media/TextToSpeech.h media/TextToSpeech.cpp
  media/VoiceClone.h media/VoiceClone.cpp
  media/WordAlign.h media/WordAlign.cpp
  media/ContentCredentials.h media/ContentCredentials.cpp
  media/SoundSearch.h media/SoundSearch.cpp
  media/SoundLibrary.h media/SoundLibrary.cpp
  media/DescribePicture.h media/DescribePicture.cpp
  media/LanguageModel.h media/LanguageModel.cpp
  media/StemSeparation.h media/StemSeparation.cpp
  media/MusicTags.h media/MusicTags.cpp
  media/BanditSeparation.h media/BanditSeparation.cpp
  media/SpeakerSeparation.h media/SpeakerSeparation.cpp
  media/LipSync.h media/LipSync.cpp
  media/LtcTimecode.h media/LtcTimecode.cpp
  media/MotionData.h media/MotionData.cpp
  media/Inpaint.h media/Inpaint.cpp
  media/ValueMap.h
  media/Rife.h media/Rife.cpp
  media/VideoDepth.h media/VideoDepth.cpp
  media/HwAccel.h media/HwAccel.cpp media/HwVulkan.h
  media/MediaPool.h media/MediaPool.cpp
  media/Relink.h media/Relink.cpp
  media/Analysis.h media/Analysis.cpp
  media/MediaReader.h media/MediaReader.cpp
  media/SceneCuts.h media/SceneCuts.cpp
  media/Proxy.h media/Proxy.cpp
  media/Inference.h media/Inference.cpp
  media/ModelRest.h media/ModelRest.cpp
  render/ColorChart.h render/ColorChart.cpp
  media/Loudness.h media/Loudness.cpp media/LoudnessMeter.cpp
  media/StereoAnalysis.h media/StereoAnalysis.cpp
  media/TakeChoice.h media/TakeChoice.cpp
  media/AudioSync.h media/AudioSync.cpp
  media/FieldRecorder.h media/FieldRecorder.cpp
  media/ImageSequence.h media/ImageSequence.cpp
  media/Interpret.h media/Interpret.cpp
  media/Pulldown.h media/Pulldown.cpp
  media/Psd.h media/Psd.cpp
  media/GainMap.h media/GainMap.cpp
  media/ThreadScheduling.h
  media/DualSystem.h media/DualSystem.cpp
  media/SpeakerSwitch.h media/SpeakerSwitch.cpp
  media/AutoDuck.h media/AutoDuck.cpp
  media/Breaths.h media/Breaths.cpp
  media/Offload.h media/Offload.cpp
  media/Recover.h media/Recover.cpp
  media/MicBleed.h media/MicBleed.cpp
  media/Tracking.h media/Tracking.cpp
  media/CameraSolve.h media/CameraSolve.cpp
  media/Reframe.h media/Reframe.cpp
  media/Capture.h media/Capture.cpp
  media/Tether.h media/Tether.cpp
  media/WhipEndpoint.h media/WhipEndpoint.cpp
  media/ModelFiles.h media/ModelFiles.cpp
  media/Sofa.h media/Sofa.cpp
  media/LensDatabase.h media/LensDatabase.cpp
  media/LensCalibration.h media/LensCalibration.cpp
  media/Segmenter.h media/Segmenter.cpp
  media/Diarizer.h media/Diarizer.cpp
  media/VisualSearch.h media/VisualSearch.cpp
  media/SpeechSearch.h media/SpeechSearch.cpp
  media/TextReader.h media/TextReader.cpp
  media/SpeechEnhance.h media/SpeechEnhance.cpp
  media/BandwidthExtension.h media/BandwidthExtension.cpp
  media/Beats.h media/Beats.cpp
  media/Translator.h media/Translator.cpp
  media/InterfaceDrafts.h media/InterfaceDrafts.cpp
  render/Processing.h render/Processing.cpp render/TransferTables.h
  render/Ofx.h render/Ofx.cpp render/OfxCl.h render/OfxCl.cpp render/OfxGl.h render/OfxGl.cpp render/OfxRemote.h render/OfxRemote.cpp
  render/FaceRefine.h render/FaceRefine.cpp
  render/Jpeg2000.h render/Jpeg2000.cpp
  render/PackageFiles.h render/PackageFiles.cpp
  render/Imf.h render/Imf.cpp
  render/ImfEvents.h render/ImfEvents.cpp
  render/ExportEstimate.h render/ExportEstimate.cpp
  render/ProRes.h render/ProRes.cpp
  render/BroadcastMxf.h render/BroadcastMxf.cpp
  render/Adm.h render/Adm.cpp
  render/Iab.h render/Iab.cpp
  render/ImmersiveTrackFile.h render/ImmersiveTrackFile.cpp
  render/Iamf.h render/Iamf.cpp
  render/HdrStill.h render/HdrStill.cpp
  render/Relight.h render/Relight.cpp
  render/FilmLook.h render/FilmLook.cpp
  render/Retime.h render/Retime.cpp
  render/RateConversion.h render/RateConversion.cpp
  render/VideoDenoise.h render/VideoDenoise.cpp
  render/Restoration.h render/Restoration.cpp
  render/MarkMapping.h render/MarkMapping.cpp
  render/FilmScan.h render/FilmScan.cpp
  render/FrameRepair.h render/FrameRepair.cpp render/Intelligibility.h render/Intelligibility.cpp
  render/LensBlur.h render/LensBlur.cpp
  render/FollowFocus.h render/FollowFocus.cpp
  render/ConformCheck.h render/ConformCheck.cpp
  render/Shapes.h render/Shapes.cpp
  render/Title3D.h render/Title3D.cpp
  render/Titles.h render/Titles.cpp
  render/ModelRender.h render/ModelRender.cpp
  render/ModelClip.h render/ModelClip.cpp
  render/SurfaceInputs.h render/SurfaceInputs.cpp
  render/Layer3D.h render/Layer3D.cpp
  render/SceneView3D.h render/SceneView3D.cpp
  render/ShapeLayers.h render/ShapeLayers.cpp
  render/ShapeRaster.h render/ShapeRaster.cpp
  render/SplatRender.h render/SplatRender.cpp
  render/Particles.h render/Particles.cpp
  render/AafExport.h render/AafExport.cpp
  render/AvidMedia.h render/AvidMedia.cpp
  render/ClipAnalysis.h render/ClipAnalysis.cpp
  render/SampleProject.h render/SampleProject.cpp
  render/FootageWords.h render/FootageWords.cpp
  render/MusicEdit.h render/MusicEdit.cpp
  render/Highlights.h render/Highlights.cpp
  render/Liveliness.h render/Liveliness.cpp
  render/CutRecipes.h render/CutRecipes.cpp
  render/IdeaTitles.h render/IdeaTitles.cpp
  render/Shorts.h render/Shorts.cpp
  render/Letterbox.h render/Letterbox.cpp
  render/LightLevel.h render/LightLevel.cpp
  render/Hdr10Plus.h render/Hdr10Plus.cpp
  render/AdaptiveHdr.h render/AdaptiveHdr.cpp
  control/Midi.h control/Midi.cpp
  control/MidiMap.h control/MidiMap.cpp
  control/MackieControl.h control/MackieControl.cpp
  control/Hui.h control/Hui.cpp
  control/Osc.h control/Osc.cpp control/AdmOsc.h control/AdmOsc.cpp
  control/Hid.h control/Hid.cpp
  control/SpeedEditor.h control/SpeedEditor.cpp
  control/Tangent.h control/Tangent.cpp
  control/TangentMaps.h control/TangentMaps.cpp
  control/SerialPort.h control/SerialPort.cpp
  control/NinePin.h control/NinePin.cpp
  control/DeckCapture.h control/DeckCapture.cpp
  render/Versions.h render/Versions.cpp
  render/SimpleExport.h render/SimpleExport.cpp
  render/PolishRecipes.h render/PolishRecipes.cpp
  render/ReviewExport.h render/ReviewExport.cpp
  render/DcpMxf.h render/DcpMxf.cpp
  render/Dcp.h render/Dcp.cpp
  render/DcpSecurity.h render/DcpSecurity.cpp
  render/DcpFacilities.h render/DcpFacilities.cpp
  render/XmlCanonical.h render/XmlCanonical.cpp
  render/RoomTone.h render/RoomTone.cpp
  render/ExtendClip.h render/ExtendClip.cpp
  render/PaperEdit.h render/PaperEdit.cpp
  render/VfxPull.h render/VfxPull.cpp
  render/VfxShots.h render/VfxShots.cpp
  render/Spherical.h render/Spherical.cpp
  render/SelfTest.h render/SelfTest.cpp
  render/PerfBudget.h render/PerfBudget.cpp
  render/FrameSpread.h render/FrameSpread.cpp
  render/VideoDepthGpu.h render/VideoDepthGpu.cpp
  render/Stereo.h render/Stereo.cpp
  render/SpatialVideo.h render/SpatialVideo.cpp
  render/ClipPlacement.h render/ClipPlacement.cpp
  render/AudioReactive.h render/AudioReactive.cpp
  core/Expression.h render/Expressions.cpp
  render/QualityCheck.h render/QualityCheck.cpp
  render/FocusCheck.h render/FocusCheck.cpp
  render/EncodeCompare.h render/EncodeCompare.cpp
  render/VmafConvert.cpp
  render/LongGopCopy.h render/LongGopCopy.cpp
  render/HrdCheck.h render/HrdCheck.cpp render/NalBits.h
  render/SdhDraft.h render/SdhDraft.cpp
  render/LutExport.h render/LutExport.cpp
  render/LutToGrade.h render/LutToGrade.cpp
  render/GrainMatch.h render/GrainMatch.cpp
  render/Av1FilmGrain.h render/Av1FilmGrain.cpp
  render/Av1Headers.h render/Av1Headers.cpp
  render/Av1GrainExport.h render/Av1GrainExport.cpp
  render/CodingRegions.h render/CodingRegions.cpp
  render/ProjectManager.h render/ProjectManager.cpp
  render/AutoBroll.h render/AutoBroll.cpp
  render/AutoMix.h render/AutoMix.cpp
  render/VoiceMatch.h render/VoiceMatch.cpp
  render/DialogueMatch.h render/DialogueMatch.cpp
  render/ColorSpace.h render/ColorSpace.cpp
  render/Gamut.h render/Gamut.cpp
  render/ColorSlice.h render/ColorSlice.cpp
  render/CleanPlate.h render/CleanPlate.cpp
  render/Fdl.h render/Fdl.cpp
  render/Crosstalk.h render/Crosstalk.cpp
  render/Clf.h render/Clf.cpp
  render/Amf.h render/Amf.cpp
  render/HdrView.h render/HdrView.cpp
  render/Ocio.h render/Ocio.cpp
  render/Compositor.h render/Compositor.cpp
  render/LearnFromClip.h render/LearnFromClip.cpp
  render/GpuCompositor.h render/GpuCompositor.cpp
  render/ShaderStore.h render/ShaderStore.cpp
  render/OGraf.h render/OGraf.cpp
  render/Gallery.h render/Gallery.cpp
  render/LinedScript.h render/LinedScript.cpp
  render/LoudnessReport.h render/LoudnessReport.cpp
  render/ShotGroups.h render/ShotGroups.cpp
  render/FilmLists.h render/FilmLists.cpp
  render/PaperworkOutput.h render/PaperworkOutput.cpp
  render/ImageSubtitles.h render/ImageSubtitles.cpp
  render/TrimPasses.h render/TrimPasses.cpp
  render/AutoTrims.h render/AutoTrims.cpp
  render/ScopeGrade.h render/ScopeGrade.cpp
  render/DialogueLoudness.h render/DialogueLoudness.cpp
  render/RenderCache.h render/RenderCache.cpp
  render/AudioFx.h render/AudioFx.cpp
  render/VideoFx.h render/VideoFx.cpp
  render/StyleFx.h render/StyleFx.cpp
  render/BevelFx.h render/BevelFx.cpp
  render/PaintFx.h render/PaintFx.cpp
  render/MeshWarp.h render/MeshWarp.cpp
  render/SurfaceTrack.h render/SurfaceTrack.cpp
  render/VolumeMask.h render/VolumeMask.cpp
  render/TemporalFx.h render/TemporalFx.cpp
  render/Deconvolve.h render/Deconvolve.cpp
  render/Exporter.h render/Exporter.cpp render/ExportScaler.h render/ExportScaler.cpp
  render/RenderFarm.h render/RenderFarm.cpp
  render/FarmStore.h render/FarmStore.cpp render/FarmWire.h
  render/FarmServer.h render/FarmServer.cpp
  render/FarmService.h render/FarmService.cpp
  render/BackgroundJobs.h render/BackgroundJobs.cpp
  render/EncodeFolders.h render/EncodeFolders.cpp
  render/SegmentedExport.h render/SegmentedExport.cpp
  render/StreamingPackage.h render/StreamingPackage.cpp
  render/Ac3.h render/Ac3.cpp
  render/TsSegments.h render/TsSegments.cpp
  render/LivePackage.h render/LivePackage.cpp
  render/LiveShots.h render/LiveShots.cpp
  render/IngestProfile.h render/IngestProfile.cpp
  render/TimeLabels.h render/TimeLabels.cpp
  render/Dmcvt.h render/Dmcvt.cpp
  render/Scte35.h render/Scte35.cpp
  render/GradeGraph.h render/GradeGraph.cpp
  render/CompositeRender.h render/CompositeRender.cpp
  render/VideoPacking.h render/VideoPacking.cpp
  render/ReferenceOutput.h render/ReferenceOutput.cpp render/NdiOutput.cpp render/DeckLinkOutput.cpp render/DeckLinkInput.h
  render/St2110.h render/St2110.cpp render/St2110Bypass.h render/St2110Bypass.cpp render/St2110Jxs.cpp render/St2110Receive.h render/St2110Receive.cpp render/Nmos.h render/Nmos.cpp
  render/Mxl.h render/Mxl.cpp
  render/Moq.h render/Moq.cpp
  render/RemoteReview.h render/RemoteReview.cpp render/WebRtcReview.h render/WebRtcReview.cpp render/WebRtcReviewPage.cpp
  render/ReviewCongestion.h render/ReviewCongestion.cpp render/ReviewGate.h render/TurnRelay.h render/TurnRelay.cpp
  render/HeadlessBrowser.h
  render/RemoteGrade.h render/RemoteGrade.cpp
  render/SkyReplace.h render/SkyReplace.cpp
  render/FaceShape.h render/FaceShape.cpp
  render/MonitorCalibration.h render/MonitorCalibration.cpp
  render/MonitorSection.h render/MonitorSection.cpp
  audio/Plugins.h audio/PluginScan.cpp audio/ClapHost.cpp
  audio/PluginHost.h audio/PluginHost.cpp audio/PluginHostInternal.h audio/PluginIpc.h audio/PluginIpc.cpp audio/PluginWire.h
  audio/AraHost.h audio/AraHost.cpp ${PROJECT_SOURCE_DIR}/third_party/ara/ARA_Library/Dispatch/ARAHostDispatch.cpp
  audio/DynLib.h audio/DynLib.cpp
  audio/PluginEffect.h audio/PluginEffect.cpp
  audio/SpeechCleanup.h audio/SpeechCleanup.cpp
  audio/DialogueAlign.h audio/DialogueAlign.cpp
  audio/ElasticAudio.h audio/ElasticAudio.cpp
  audio/Sampler.h audio/Sampler.cpp
  audio/AudioDevice.h audio/AudioDevice.cpp audio/AudioDeviceInternal.h audio/AggregateDevice.cpp audio/JackDevice.cpp audio/PortAudioDevice.cpp
  audio/RtGuard.h audio/RtGuard.cpp
  audio/RoomResponse.h audio/RoomResponse.cpp
  audio/Ltc.h audio/Ltc.cpp
  audio/LtcChase.h audio/LtcChase.cpp
  audio/AudioRepair.h audio/AudioRepair.cpp
  audio/TapeRepair.h audio/TapeRepair.cpp
  audio/SpectralRepair.h audio/SpectralRepair.cpp
  audio/TimeStretch.h audio/TimeStretch.cpp
  audio/Upmix.h audio/Upmix.cpp
)
# The learned effect's trainer is its convolutions' inner loops, written to be vectorised (media/LearnedEffect.h).
set_source_files_properties(media/LearnedEffect.cpp PROPERTIES COMPILE_OPTIONS "$<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-O3>")
target_include_directories(montage_engine PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_include_directories(montage_engine PRIVATE ${PROJECT_SOURCE_DIR}/third_party/clap/include)
# ARA 2 interfaces and host dispatch library (Apache-2.0, Celemony's SDK), for hosting ARA plug-ins (audio/AraHost).
target_include_directories(montage_engine SYSTEM PRIVATE ${PROJECT_SOURCE_DIR}/third_party/ara)
# glTF and OBJ readers (media/Model3D.cpp), as system headers so their own warnings stay theirs.
target_include_directories(montage_engine SYSTEM PRIVATE ${PROJECT_SOURCE_DIR}/third_party/cgltf ${PROJECT_SOURCE_DIR}/third_party/tinyobjloader)
# OpenFX 1.5 headers (BSD-3-Clause, the ASWF's), for hosting video plugins (render/Ofx).
target_include_directories(montage_engine PRIVATE ${PROJECT_SOURCE_DIR}/third_party/openfx/include)
# NDI SDK headers (MIT, these files only), for loading the NDI Runtime when installed (render/NdiOutput).
target_include_directories(montage_engine PRIVATE ${PROJECT_SOURCE_DIR}/third_party/ndi/include)
# DeckLink SDK 12 headers (Blackmagic's permissive licence), for the Desktop Video driver's API when installed
# (render/DeckLinkOutput: its library on Linux and macOS, its COM classes on Windows, whose headers
# scripts/decklink-win-headers.py makes from the Linux ones).
if(APPLE)
  target_include_directories(montage_engine PRIVATE ${PROJECT_SOURCE_DIR}/third_party/decklink/mac)
elseif(WIN32)
  target_include_directories(montage_engine PRIVATE ${PROJECT_SOURCE_DIR}/third_party/decklink/win)
  target_link_libraries(montage_engine PRIVATE ole32 oleaut32)
else()
  target_include_directories(montage_engine PRIVATE ${PROJECT_SOURCE_DIR}/third_party/decklink/linux)
endif()

if(MONTAGE_WITH_VST3)
  # The VST 3 interfaces and the few SDK host helpers Montage uses (MIT).
  set(VST3SDK ${PROJECT_SOURCE_DIR}/third_party/vst3sdk)
  set(MONTAGE_VST3SDK_SOURCES
    ${VST3SDK}/pluginterfaces/base/funknown.cpp
    ${VST3SDK}/pluginterfaces/base/coreiids.cpp
    ${VST3SDK}/public.sdk/source/vst/vstinitiids.cpp
    ${VST3SDK}/public.sdk/source/vst/hosting/hostclasses.cpp
    ${VST3SDK}/public.sdk/source/vst/hosting/pluginterfacesupport.cpp
    ${VST3SDK}/public.sdk/source/vst/hosting/parameterchanges.cpp
    ${VST3SDK}/public.sdk/source/vst/utility/stringconvert.cpp
    ${VST3SDK}/public.sdk/source/common/commonstringconvert.cpp
    ${VST3SDK}/public.sdk/source/common/memorystream.cpp)
  set_source_files_properties(${MONTAGE_VST3SDK_SOURCES} PROPERTIES COMPILE_OPTIONS "$<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-w>")
  target_sources(montage_engine PRIVATE audio/Vst3Host.cpp ${MONTAGE_VST3SDK_SOURCES})
  target_include_directories(montage_engine PRIVATE ${VST3SDK})
  target_compile_definitions(montage_engine PUBLIC MONTAGE_WITH_VST3)
endif()
target_compile_definitions(montage_engine PUBLIC MONTAGE_VERSION="${PROJECT_VERSION}")
target_link_libraries(montage_engine PUBLIC Qt6::Core Qt6::Gui Qt6::Xml PkgConfig::FFMPEG Threads::Threads ${CMAKE_DL_LIBS})
target_link_libraries(montage_engine PRIVATE Qt6::Network)  # (OGraf graphics: the browser's DevTools socket)
target_link_libraries(montage_engine PRIVATE montage_sqlite)
# The GPU compositor (render/GpuCompositor.h): Qt's RHI, public from Qt 6.6 (in the private GUI module, which Qt 6.9 and
# later only load when asked for by name). Older Qt builds render on the CPU, as before.
if(MONTAGE_GPU AND Qt6_VERSION VERSION_GREATER_EQUAL 6.6)
  if(NOT TARGET Qt6::GuiPrivate)
    set(QT_NO_PRIVATE_MODULE_WARNING ON)
    find_package(Qt6 QUIET COMPONENTS GuiPrivate)
  endif()
  if(TARGET Qt6::GuiPrivate)
    target_link_libraries(montage_engine PRIVATE Qt6::GuiPrivate)
    target_compile_definitions(montage_engine PUBLIC MONTAGE_WITH_GPU)
    # Hardware-decoded frames mapped into the compositor's API (Vulkan, EGL, Metal through CoreVideo, Direct3D 11).
    target_sources(montage_engine PRIVATE render/GpuHardware.h render/GpuHardware.cpp)
    if(APPLE)
      target_link_libraries(montage_engine PRIVATE "-framework CoreVideo" objc)
    endif()
    message(STATUS "GPU compositor: on (Qt ${Qt6_VERSION})")
    # Shaders compiled while running (OpenColorIO's), with Qt Shader Tools where it is installed (QShaderBaker is in
    # its private module, as QRhi is in GUI's).
    find_package(Qt6 QUIET COMPONENTS ShaderTools)
    if(TARGET Qt6::ShaderTools AND NOT TARGET Qt6::ShaderToolsPrivate)
      find_package(Qt6 QUIET COMPONENTS ShaderToolsPrivate)
    endif()
    if(TARGET Qt6::ShaderToolsPrivate)
      target_link_libraries(montage_engine PRIVATE Qt6::ShaderToolsPrivate)
      target_compile_definitions(montage_engine PRIVATE MONTAGE_WITH_GPU_SHADERS)
      message(STATUS "GPU shaders compiled at run time: on (OpenColorIO on the GPU)")
    else()
      message(STATUS "GPU shaders compiled at run time: off (Qt Shader Tools not found; OpenColorIO stays on the CPU)")
    endif()
  else()
    message(STATUS "GPU compositor: off (Qt's private GUI module was not found)")
  endif()
else()
  message(STATUS "GPU compositor: off (Qt ${Qt6_VERSION}; it needs 6.6 or later)")
endif()
if(APPLE)
  target_sources(montage_engine PRIVATE audio/AuHost.cpp)
  target_link_libraries(montage_engine PUBLIC "-framework AudioToolbox" "-framework CoreFoundation" "-framework CoreMIDI" "-framework IOKit")
endif()
if(WIN32)
  target_link_libraries(montage_engine PUBLIC winmm setupapi hid)  # MIDI (control/Midi.cpp), HID (control/Hid.cpp)
endif()
target_compile_options(montage_engine PRIVATE
  $<$<CXX_COMPILER_ID:GNU,Clang>:-Wall -Wextra -Wno-unused-parameter>)
set_target_properties(montage_engine PROPERTIES AUTOMOC OFF)
# Spelling word lists (core/SpellCheck.h), built in.
qt_add_resources(montage_engine "dictionaries" PREFIX "/montage/dict" BASE "${CMAKE_CURRENT_SOURCE_DIR}/resources/dict"
  FILES resources/dict/english.txt resources/dict/american.txt resources/dict/british.txt)
# The font DCP subtitles are drawn in (render/Dcp.h; SIL OFL 1.1, LICENSES/OFL-1.1-Liberation.txt).
qt_add_resources(montage_engine "fonts" PREFIX "/montage/fonts" BASE "${CMAKE_CURRENT_SOURCE_DIR}/resources/fonts"
  FILES resources/fonts/LiberationSans-Regular.ttf)
# The starter pack (core/StarterPack.h): CC0 music and sound effects, each listed with its source, author, licence and
# SHA-256 in starter.json, and the titles and transitions listed there.
qt_add_resources(montage_engine "starter" PREFIX "/montage/starter" BASE "${CMAKE_CURRENT_SOURCE_DIR}/resources/starter"
  FILES resources/starter/starter.json resources/starter/media/bossa-nova.ogg resources/starter/media/chill-lofi.ogg
        resources/starter/media/happy-lullaby.ogg resources/starter/media/door-close.ogg resources/starter/media/applause.ogg)

if(MONTAGE_WITH_LV2)
  pkg_check_modules(LILV IMPORTED_TARGET GLOBAL lilv-0>=0.24)
  if(LILV_FOUND)
    message(STATUS "lilv ${LILV_VERSION}: LV2 hosting enabled")
    target_sources(montage_engine PRIVATE audio/Lv2Host.cpp)
    target_link_libraries(montage_engine PRIVATE PkgConfig::LILV)
    target_compile_definitions(montage_engine PUBLIC MONTAGE_WITH_LV2)
  else()
    message(STATUS "lilv not found: LV2 plugins are listed but not hosted")
  endif()
endif()
# Capture devices (cameras and sound cards) through libavdevice; network feeds need only libavformat.
pkg_check_modules(AVDEVICE IMPORTED_TARGET GLOBAL libavdevice)
if(AVDEVICE_FOUND)
  message(STATUS "libavdevice ${AVDEVICE_VERSION}: recording from capture devices enabled")
  target_link_libraries(montage_engine PRIVATE PkgConfig::AVDEVICE)
  target_compile_definitions(montage_engine PRIVATE MONTAGE_WITH_AVDEVICE)
else()
  message(STATUS "libavdevice not found: recording from network feeds only")
endif()
if(MONTAGE_WITH_LIBRAW)
  pkg_check_modules(LIBRAW IMPORTED_TARGET GLOBAL libraw>=0.20)
  if(LIBRAW_FOUND)
    message(STATUS "LibRaw ${LIBRAW_VERSION}: camera raw stills enabled")
    target_link_libraries(montage_engine PRIVATE PkgConfig::LIBRAW)
    target_compile_definitions(montage_engine PRIVATE MONTAGE_WITH_LIBRAW)
  else()
    message(STATUS "LibRaw not found: camera raw stills are not read")
  endif()
endif()
if(MONTAGE_WITH_JXL)
  pkg_check_modules(LIBJXL IMPORTED_TARGET GLOBAL libjxl>=0.7 libjxl_threads>=0.7)
  # A package is built with the libjxl that has the decoder's fixes for hostile files, or not at all.
  if(MONTAGE_REQUIRE_JXL_VERSION AND NOT LIBJXL_FOUND)
    message(FATAL_ERROR "libjxl not found (MONTAGE_REQUIRE_JXL_VERSION is ${MONTAGE_REQUIRE_JXL_VERSION})")
  elseif(MONTAGE_REQUIRE_JXL_VERSION AND LIBJXL_libjxl_VERSION VERSION_LESS "${MONTAGE_REQUIRE_JXL_VERSION}")
    message(FATAL_ERROR "libjxl ${LIBJXL_libjxl_VERSION} is older than ${MONTAGE_REQUIRE_JXL_VERSION} (MONTAGE_REQUIRE_JXL_VERSION)")
  endif()
  if(LIBJXL_FOUND)
    message(STATUS "libjxl ${LIBJXL_libjxl_VERSION}: JPEG XL read and written directly")
    target_link_libraries(montage_engine PRIVATE PkgConfig::LIBJXL)
    target_compile_definitions(montage_engine PRIVATE MONTAGE_WITH_JXL)
    # Little CMS (libjxl's own colour management): a file whose ICC profile, or encoding, is none of Montage's spaces
    # converted through it to linear light, rather than refused.
    pkg_check_modules(LCMS2 IMPORTED_TARGET GLOBAL lcms2>=2.8)
    if(LCMS2_FOUND)
      message(STATUS "Little CMS ${LCMS2_VERSION}: JPEG XL colour profiles converted")
      target_link_libraries(montage_engine PRIVATE PkgConfig::LCMS2)
      set_property(SOURCE media/Jxl.cpp APPEND PROPERTY COMPILE_DEFINITIONS MONTAGE_WITH_LCMS2)
    else()
      message(STATUS "Little CMS not found: JPEG XL files in colour profiles that are none of Montage's spaces are refused")
    endif()
  else()
    message(STATUS "libjxl not found: JPEG XL is read through FFmpeg only, and not written")
  endif()
endif()
if(MONTAGE_WITH_AV2)
  # Found from AV2_ROOT (scripts/build-av2.sh) or pkg-config, never fetched. Only media/Av2.cpp sees the libraries'
  # headers and the definition, so turning AV2 on or off rebuilds that file alone; everything else asks av2Available().
  if(AV2_ROOT)
    list(PREPEND CMAKE_PREFIX_PATH "${AV2_ROOT}")
  endif()
  pkg_check_modules(AV2 avm>=1.0 dav2d)
  if(AV2_FOUND)
    message(STATUS "AV2: dav2d ${AV2_dav2d_VERSION} reads it, AVM ${AV2_avm_VERSION} writes it (both licences flagged: not for packages)")
    set_property(SOURCE media/Av2.cpp APPEND PROPERTY INCLUDE_DIRECTORIES ${AV2_INCLUDE_DIRS})
    set_property(SOURCE media/Av2.cpp APPEND PROPERTY COMPILE_DEFINITIONS MONTAGE_WITH_AV2)
    # (static libraries as scripts/build-av2.sh installs them; their threads and libdl come with the engine's)
    target_link_libraries(montage_engine PRIVATE ${AV2_LINK_LIBRARIES} m)
  else()
    message(FATAL_ERROR "MONTAGE_WITH_AV2 is on but AVM and dav2d are not found: build them with scripts/build-av2.sh <prefix> and set AV2_ROOT=<prefix>")
  endif()
endif()
if(MONTAGE_WITH_JPEGXS)
  # Found from SVTJPEGXS_ROOT (scripts/build-svt-jpegxs.sh) or pkg-config, never fetched. Only media/JpegXs.cpp sees its
  # headers and the definition; everything else asks jpegXsAvailable().
  if(SVTJPEGXS_ROOT)
    list(PREPEND CMAKE_PREFIX_PATH "${SVTJPEGXS_ROOT}")
  endif()
  pkg_check_modules(SVTJPEGXS SvtJpegxs>=0.10)
  if(SVTJPEGXS_FOUND)
    message(STATUS "SVT-JPEG-XS ${SVTJPEGXS_VERSION}: JPEG XS read and written")
    set_property(SOURCE media/JpegXs.cpp APPEND PROPERTY INCLUDE_DIRECTORIES ${SVTJPEGXS_INCLUDE_DIRS})
    set_property(SOURCE media/JpegXs.cpp APPEND PROPERTY COMPILE_DEFINITIONS MONTAGE_WITH_JPEGXS)
    # (the static library as the script installs it, with its threads and libm)
    target_link_libraries(montage_engine PRIVATE ${SVTJPEGXS_LINK_LIBRARIES} ${SVTJPEGXS_STATIC_LDFLAGS_OTHER} m)
    # (its NASM objects carry no stack note, which would leave every program's stack executable on ELF systems)
    if(NOT APPLE AND NOT WIN32)
      target_link_options(montage_engine INTERFACE "LINKER:-z,noexecstack")
    endif()
  elseif(MONTAGE_REQUIRE_JPEGXS)
    message(FATAL_ERROR "MONTAGE_REQUIRE_JPEGXS is on but SVT-JPEG-XS is not found: build it with scripts/build-svt-jpegxs.sh <prefix> and set SVTJPEGXS_ROOT=<prefix>")
  else()
    message(STATUS "SVT-JPEG-XS not found: JPEG XS is not read or written (scripts/build-svt-jpegxs.sh <prefix>, then SVTJPEGXS_ROOT=<prefix>)")
  endif()
endif()
if(MONTAGE_WITH_VMAF)
  # (libvmaf as CMakeLists.txt builds it, with its models compiled in; only Compare Encode calls it)
  target_link_libraries(montage_engine PRIVATE montage_vmaf)
  set_property(SOURCE render/EncodeCompare.cpp APPEND PROPERTY COMPILE_DEFINITIONS MONTAGE_WITH_VMAF)
  if(MONTAGE_VMAF_HDR_CARRIED)
    # (the HDR models fetched and checked: carried compiled in)
    set_property(SOURCE render/EncodeCompare.cpp APPEND PROPERTY COMPILE_DEFINITIONS MONTAGE_VMAF_HDR_CARRIED)
  endif()
endif()
if(MONTAGE_WITH_MYSOFA)
  # (Not as an imported target: MSYS2's libmysofa.pc names "/ucrt64/include", a path CMake cannot see.)
  pkg_check_modules(MYSOFA libmysofa>=1.0)
  if(MYSOFA_FOUND)
    # SOFA files are read from memory (a zip's entry), which older libmysofa cannot.
    include(CheckSymbolExists)
    set(CMAKE_REQUIRED_INCLUDES ${MYSOFA_INCLUDE_DIRS})
    set(CMAKE_REQUIRED_LIBRARIES ${MYSOFA_LINK_LIBRARIES})
    check_symbol_exists(mysofa_load_data mysofa.h MONTAGE_MYSOFA_LOAD_DATA)
    unset(CMAKE_REQUIRED_INCLUDES)
    unset(CMAKE_REQUIRED_LIBRARIES)
  endif()
  if(MYSOFA_FOUND AND MONTAGE_MYSOFA_LOAD_DATA)
    message(STATUS "libmysofa ${MYSOFA_VERSION}: SOFA HRTFs for binaural ambisonics enabled")
    foreach(dir ${MYSOFA_INCLUDE_DIRS})
      if(EXISTS "${dir}")
        target_include_directories(montage_engine PRIVATE "${dir}")
      endif()
    endforeach()
    target_compile_options(montage_engine PRIVATE ${MYSOFA_CFLAGS_OTHER})
    target_link_libraries(montage_engine PRIVATE ${MYSOFA_LINK_LIBRARIES})
    target_compile_definitions(montage_engine PRIVATE MONTAGE_WITH_MYSOFA)
  else()
    message(STATUS "libmysofa (with mysofa_load_data) not found: ambisonics is heard binaurally through the spherical head model only")
  endif()
endif()
if(MONTAGE_WITH_OPENJPEG)
  pkg_check_modules(OPENJPEG IMPORTED_TARGET GLOBAL libopenjp2>=2.5)
  if(OPENJPEG_FOUND)
    message(STATUS "OpenJPEG ${OPENJPEG_VERSION}: IMF export enabled")
    target_link_libraries(montage_engine PRIVATE PkgConfig::OPENJPEG)
    target_compile_definitions(montage_engine PRIVATE MONTAGE_WITH_OPENJPEG)
  else()
    message(STATUS "OpenJPEG 2.5 not found: IMF masters cannot be made")
  endif()
endif()
if(MONTAGE_WITH_OPENSSL)
  find_package(OpenSSL 3 QUIET COMPONENTS Crypto)
  if(OPENSSL_FOUND)
    message(STATUS "OpenSSL ${OPENSSL_VERSION}: encrypted DCPs and KDMs enabled")
    target_link_libraries(montage_engine PRIVATE OpenSSL::Crypto)
    target_compile_definitions(montage_engine PRIVATE MONTAGE_WITH_OPENSSL)
  elseif(MONTAGE_REQUIRE_OPENSSL)
    message(FATAL_ERROR "OpenSSL 3 not found (MONTAGE_REQUIRE_OPENSSL is on)")
  else()
    message(STATUS "OpenSSL 3 not found: DCPs cannot be encrypted")
  endif()
endif()
if(MONTAGE_HAVE_WEBRTC)
  message(STATUS "libdatachannel: live review in a browser enabled")
  # (and libjuice, the ICE library it brings, whose own header the browser review's held UDP port uses)
  target_link_libraries(montage_engine PRIVATE datachannel LibJuice::LibJuice OpenSSL::SSL OpenSSL::Crypto)
  target_compile_definitions(montage_engine PRIVATE MONTAGE_WITH_WEBRTC)
endif()
if(MONTAGE_HAVE_MOQ)
  message(STATUS "picoquic: Media over QUIC enabled")
  target_link_libraries(montage_engine PRIVATE picoquic-core OpenSSL::Crypto)
  # (on render/Moq.cpp alone, the only file that calls it)
  set_source_files_properties(render/Moq.cpp PROPERTIES COMPILE_DEFINITIONS MONTAGE_WITH_MOQ
    INCLUDE_DIRECTORIES ${MONTAGE_PICOTLS_INCLUDE})
endif()
if(MONTAGE_WITH_OCIO)
  find_package(OpenColorIO 2.1 CONFIG QUIET)
  if(OpenColorIO_FOUND)
    message(STATUS "OpenColorIO ${OpenColorIO_VERSION}: OCIO transforms enabled")
    target_link_libraries(montage_engine PRIVATE OpenColorIO::OpenColorIO)
    target_compile_definitions(montage_engine PUBLIC MONTAGE_WITH_OCIO)
  else()
    # Debian/Ubuntu install the CMake package where find_package does not look.
    pkg_check_modules(OCIO IMPORTED_TARGET OpenColorIO>=2.1)
  endif()
  if(OCIO_FOUND)
    message(STATUS "OpenColorIO ${OCIO_VERSION} (pkg-config): OCIO transforms enabled")
    target_link_libraries(montage_engine PRIVATE PkgConfig::OCIO)
    target_compile_definitions(montage_engine PUBLIC MONTAGE_WITH_OCIO)
  elseif(NOT OpenColorIO_FOUND)
    message(STATUS "OpenColorIO not found: OCIO transforms disabled")
  endif()
endif()
if(MONTAGE_WITH_ONNXRUNTIME)
  # Microsoft's release archive (unpacked at ONNXRUNTIME_ROOT, or /opt/onnxruntime)
  # is found by its header and library: its CMake and pkg-config files name a
  # lib64 folder it does not have. Homebrew ships a CMake package, MSYS2 a
  # pkg-config file.
  if(NOT ONNXRUNTIME_ROOT)
    if(DEFINED ENV{ONNXRUNTIME_ROOT})
      set(ONNXRUNTIME_ROOT $ENV{ONNXRUNTIME_ROOT})
    elseif(EXISTS /opt/onnxruntime/include/onnxruntime_cxx_api.h)
      set(ONNXRUNTIME_ROOT /opt/onnxruntime)
    endif()
  endif()
  set(MONTAGE_ORT_TARGET "")
  if(ONNXRUNTIME_ROOT)
    find_path(ORT_INCLUDE_DIR onnxruntime_cxx_api.h PATHS ${ONNXRUNTIME_ROOT}
      PATH_SUFFIXES include include/onnxruntime NO_DEFAULT_PATH)
    find_library(ORT_LIBRARY onnxruntime PATHS ${ONNXRUNTIME_ROOT} PATH_SUFFIXES lib lib64 NO_DEFAULT_PATH)
    if(ORT_INCLUDE_DIR AND ORT_LIBRARY)
      add_library(montage_onnxruntime INTERFACE)
      target_include_directories(montage_onnxruntime INTERFACE ${ORT_INCLUDE_DIR})
      target_link_libraries(montage_onnxruntime INTERFACE ${ORT_LIBRARY})
      set(MONTAGE_ORT_TARGET montage_onnxruntime)
      message(STATUS "ONNX Runtime (${ORT_LIBRARY}): object masks enabled")
    endif()
  endif()
  if(NOT MONTAGE_ORT_TARGET)
    find_package(onnxruntime CONFIG QUIET)
    if(onnxruntime_FOUND AND TARGET onnxruntime::onnxruntime)
      set(MONTAGE_ORT_TARGET onnxruntime::onnxruntime)
      message(STATUS "ONNX Runtime ${onnxruntime_VERSION}: object masks enabled")
    else()
      pkg_check_modules(ORT IMPORTED_TARGET libonnxruntime>=1.16)
      if(ORT_FOUND)
        set(MONTAGE_ORT_TARGET PkgConfig::ORT)
        message(STATUS "ONNX Runtime ${ORT_VERSION} (pkg-config): object masks enabled")
      endif()
    endif()
  endif()
  if(MONTAGE_ORT_TARGET)
    target_link_libraries(montage_engine PRIVATE ${MONTAGE_ORT_TARGET})
    target_compile_definitions(montage_engine PUBLIC MONTAGE_WITH_ONNXRUNTIME)
    if(WIN32)
      find_file(MONTAGE_ORT_DLL_PATH NAMES onnxruntime.dll libonnxruntime.dll
        HINTS ${ONNXRUNTIME_ROOT}/lib ${ONNXRUNTIME_ROOT}/bin ${ORT_PREFIX}/bin ${onnxruntime_DIR}/../../../bin
        PATH_SUFFIXES bin NO_CACHE)
      set(MONTAGE_ORT_DLL "${MONTAGE_ORT_DLL_PATH}" CACHE INTERNAL "ONNX Runtime DLL copied beside the programs")
      message(STATUS "ONNX Runtime DLL: ${MONTAGE_ORT_DLL}")
    endif()
  elseif(MONTAGE_REQUIRE_ONNXRUNTIME)
    message(FATAL_ERROR "ONNX Runtime not found (set ONNXRUNTIME_ROOT)")
  else()
    message(STATUS "ONNX Runtime not found: object masks can be shown but not tracked")
  endif()
endif()
if(MONTAGE_WITH_C2PA)
  # c2pa-rs's C API as a static library (scripts/build-c2pa.sh), with the system libraries rustc says it needs (in
  # its order, repeats kept: the Windows GNU toolchain's runtime libraries need them).
  if(NOT C2PA_ROOT)
    if(DEFINED ENV{C2PA_ROOT})
      set(C2PA_ROOT $ENV{C2PA_ROOT})
    elseif(EXISTS /opt/c2pa/include/c2pa.h)
      set(C2PA_ROOT /opt/c2pa)
    endif()
  endif()
  if(C2PA_ROOT)
    find_path(C2PA_INCLUDE_DIR c2pa.h PATHS ${C2PA_ROOT}/include NO_DEFAULT_PATH)
    find_file(C2PA_LIBRARY libc2pa_c.a PATHS ${C2PA_ROOT}/lib NO_DEFAULT_PATH)
  endif()
  if(C2PA_INCLUDE_DIR AND C2PA_LIBRARY)
    set(C2PA_NATIVE "")
    if(EXISTS ${C2PA_ROOT}/lib/c2pa-native-libs.txt)
      file(READ ${C2PA_ROOT}/lib/c2pa-native-libs.txt C2PA_NATIVE_TEXT)
      string(STRIP "${C2PA_NATIVE_TEXT}" C2PA_NATIVE_TEXT)
      separate_arguments(C2PA_NATIVE_ARGS UNIX_COMMAND "${C2PA_NATIVE_TEXT}")
      set(framework OFF)
      foreach(arg IN LISTS C2PA_NATIVE_ARGS)
        if(framework)
          list(APPEND C2PA_NATIVE "-framework ${arg}")
          set(framework OFF)
        elseif(arg STREQUAL "-framework")
          set(framework ON)
        elseif(arg MATCHES "^-l(.+)$")
          list(APPEND C2PA_NATIVE ${CMAKE_MATCH_1})
        elseif(arg MATCHES "^(.+)\\.lib$")
          list(APPEND C2PA_NATIVE ${CMAKE_MATCH_1})
        endif()
      endforeach()
    endif()
    add_library(montage_c2pa INTERFACE)
    target_include_directories(montage_c2pa INTERFACE ${C2PA_INCLUDE_DIR})
    # A static library: its functions are not imported from a DLL (c2pa.h declares them dllimport on Windows otherwise).
    target_compile_definitions(montage_c2pa INTERFACE C2PA_DYNAMIC_LOADING=1)
    target_link_libraries(montage_c2pa INTERFACE ${C2PA_LIBRARY} ${C2PA_NATIVE})
    target_link_libraries(montage_engine PRIVATE montage_c2pa)
    target_compile_definitions(montage_engine PUBLIC MONTAGE_WITH_C2PA)
    message(STATUS "C2PA (${C2PA_LIBRARY}; ${C2PA_NATIVE}): Content Credentials enabled")
  elseif(MONTAGE_REQUIRE_C2PA)
    message(FATAL_ERROR "C2PA library not found (run scripts/build-c2pa.sh and set C2PA_ROOT)")
  else()
    message(STATUS "C2PA library not found: exports are not signed with Content Credentials")
  endif()
endif()
if(MONTAGE_WITH_OPENEXR)
  target_link_libraries(montage_engine PRIVATE OpenEXR::OpenEXR)
  # OpenJPH's own API (HTJ2K codestreams for IMF), compiled into OpenEXRCore.
  # And zstd's (SPZ splat files), compiled into OpenEXRCore too.
  target_include_directories(montage_engine PRIVATE ${openexr_SOURCE_DIR}/external/OpenJPH/src/core/common
                                                    ${openexr_SOURCE_DIR}/external/OpenJPH/src/core/openjph
                                                    ${openexr_SOURCE_DIR}/external/zstd/lib)
  # From 3.5.4 OpenEXR builds its OpenJPH under a namespace of its own (so that it cannot clash with another OpenJPH
  # in the program): the source that uses OpenJPH's API is compiled with the same names, where this OpenEXR has them.
  file(STRINGS ${openexr_SOURCE_DIR}/src/lib/OpenEXRCore/CMakeLists.txt MONTAGE_OJPH_RENAMED REGEX "_openexr_ojph_renames")
  if(MONTAGE_OJPH_RENAMED AND OPENEXR_INTERNAL_IMF_NAMESPACE)
    set_property(SOURCE render/Jpeg2000.cpp APPEND PROPERTY COMPILE_DEFINITIONS
      ojph=${OPENEXR_INTERNAL_IMF_NAMESPACE}_ojph
      ojph_aligned_malloc=${OPENEXR_INTERNAL_IMF_NAMESPACE}_ojph_aligned_malloc
      ojph_aligned_free=${OPENEXR_INTERNAL_IMF_NAMESPACE}_ojph_aligned_free)
  endif()
  target_compile_definitions(montage_engine PUBLIC MONTAGE_WITH_OPENEXR)
endif()
if(WIN32)
  # (ST 2110's UDP sockets and interface list: render/St2110)
  target_link_libraries(montage_engine PRIVATE ws2_32 iphlpapi)
endif()
if(MONTAGE_WITH_OMT)
  # Open Media Transport: the protocol (media/Omt), a reference output (render/OmtOutput) and a Capture source.
  target_sources(montage_engine PRIVATE media/Omt.h media/Omt.cpp media/OmtNet.h media/OmtNet.cpp media/OmtDiscovery.cpp
                                        render/OmtOutput.cpp)
  target_link_libraries(montage_engine PRIVATE montage_vmx)
  target_compile_definitions(montage_engine PUBLIC MONTAGE_WITH_OMT)
  if(WIN32)
    target_link_libraries(montage_engine PRIVATE ws2_32 iphlpapi)
  endif()
endif()
if(MONTAGE_WITH_MXL)
  # The Media eXchange Layer (render/Mxl.h): its shared library as scripts/build-mxl.sh builds it (MXL_ROOT, else
  # /opt/mxl). Linux and macOS only.
  if(NOT MXL_ROOT)
    if(DEFINED ENV{MXL_ROOT})
      set(MXL_ROOT $ENV{MXL_ROOT})
    else()
      set(MXL_ROOT /opt/mxl)
    endif()
  endif()
  # (looked for again when the place changes, or when what was found there has gone)
  if(NOT "${MXL_ROOT}" STREQUAL "${MONTAGE_MXL_LOOKED_IN}" OR (MONTAGE_MXL_LIBRARY AND NOT EXISTS "${MONTAGE_MXL_LIBRARY}"))
    unset(MONTAGE_MXL_INCLUDE_DIR CACHE)
    unset(MONTAGE_MXL_LIBRARY CACHE)
  endif()
  set(MONTAGE_MXL_LOOKED_IN "${MXL_ROOT}" CACHE INTERNAL "Where MXL was last looked for")
  find_path(MONTAGE_MXL_INCLUDE_DIR mxl/flow.h PATHS ${MXL_ROOT}/include NO_DEFAULT_PATH)
  find_library(MONTAGE_MXL_LIBRARY mxl PATHS ${MXL_ROOT}/lib NO_DEFAULT_PATH)
  if(MONTAGE_MXL_INCLUDE_DIR AND MONTAGE_MXL_LIBRARY AND NOT WIN32)
    # (on render/Mxl.cpp alone, the only file that calls it: turning MXL on or off rebuilds nothing else)
    set_source_files_properties(render/Mxl.cpp PROPERTIES INCLUDE_DIRECTORIES ${MONTAGE_MXL_INCLUDE_DIR}
                                COMPILE_DEFINITIONS MONTAGE_WITH_MXL)
    target_link_libraries(montage_engine PRIVATE ${MONTAGE_MXL_LIBRARY})
    message(STATUS "MXL (${MONTAGE_MXL_LIBRARY}): the program out as MXL flows")
  else()
    # (looked for again at the next configure, as MXL_ROOT may then be given)
    unset(MONTAGE_MXL_INCLUDE_DIR CACHE)
    unset(MONTAGE_MXL_LIBRARY CACHE)
    message(STATUS "MXL not found: no MXL flows (scripts/build-mxl.sh, then MXL_ROOT)")
  endif()
endif()
if(MONTAGE_WITH_BMX)
  target_sources(montage_engine PRIVATE render/MxfFiles.h render/MxfFiles.cpp)
  target_link_libraries(montage_engine PRIVATE bmx)
  target_compile_definitions(montage_engine PUBLIC MONTAGE_WITH_BMX)
endif()
if(MONTAGE_WITH_SPATIAL_VIDEO)
  target_link_libraries(montage_engine PRIVATE montage_x265)
  target_compile_definitions(montage_engine PUBLIC MONTAGE_WITH_SPATIAL_VIDEO)
endif()
if(MONTAGE_WITH_FDL)
  target_link_libraries(montage_engine PRIVATE montage_fdl)
  target_compile_definitions(montage_engine PUBLIC MONTAGE_WITH_FDL)
endif()
if(MONTAGE_WITH_THORVG)
  target_link_libraries(montage_engine PRIVATE montage_thorvg)
  target_compile_definitions(montage_engine PUBLIC MONTAGE_WITH_THORVG)
endif()

# The audio callback's guard (audio/RtGuard.h), on Linux: it counts locks and waits by passing the pthread calls through
# itself, and allocations by having the linker send the program's own calls through its wrappers (nothing is replaced).
# Off for builds whose tools define those calls themselves (a thread sanitizer).
option(MONTAGE_RT_GUARD_INTERPOSE "Count allocations, locks and waits inside the audio device's callback (Linux)" ON)
if(MONTAGE_RT_GUARD_INTERPOSE AND CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_SIZEOF_VOID_P EQUAL 8)
  set_source_files_properties(audio/RtGuard.cpp PROPERTIES COMPILE_DEFINITIONS "MONTAGE_RT_GUARD_INTERPOSE;MONTAGE_RT_GUARD_WRAP")
  foreach(sym malloc calloc realloc free posix_memalign aligned_alloc _Znwm _Znam _ZnwmRKSt9nothrow_t _ZnamRKSt9nothrow_t
              _ZdlPv _ZdaPv _ZdlPvm _ZdaPvm)
    target_link_options(montage_engine INTERFACE "LINKER:--wrap=${sym}")
  endforeach()
endif()
if(MONTAGE_WITH_PORTAUDIO)
  target_link_libraries(montage_engine PRIVATE montage_portaudio)
  target_compile_definitions(montage_engine PRIVATE MONTAGE_WITH_PORTAUDIO)
endif()

if(MONTAGE_WITH_LUA)
  target_link_libraries(montage_engine PRIVATE montage_lua)
  target_compile_definitions(montage_engine PUBLIC MONTAGE_WITH_LUA)
endif()

if(MONTAGE_WITH_RNNOISE)
  target_link_libraries(montage_engine PRIVATE montage_rnnoise)
  target_compile_definitions(montage_engine PUBLIC MONTAGE_WITH_RNNOISE)
endif()

# Without whisper the transcriber reports that speech recognition is unavailable.
target_sources(montage_engine PRIVATE media/Transcriber.h media/Transcriber.cpp)

# RIFE's graph without its weights (scripts/gen-rife-graph.py), compiled in as bytes.
set(MONTAGE_RIFE_GRAPH ${CMAKE_CURRENT_SOURCE_DIR}/media/rife-4.26.onnx)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${MONTAGE_RIFE_GRAPH})
file(READ ${MONTAGE_RIFE_GRAPH} MONTAGE_RIFE_HEX HEX)
file(SIZE ${MONTAGE_RIFE_GRAPH} MONTAGE_RIFE_SIZE)
string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," MONTAGE_RIFE_BYTES "${MONTAGE_RIFE_HEX}")
configure_file(media/RifeGraph.cpp.in ${CMAKE_CURRENT_BINARY_DIR}/RifeGraph.cpp @ONLY)
target_sources(montage_engine PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/RifeGraph.cpp)
# Spleeter's graphs without their weights (scripts/gen-spleeter-graph.py), compiled in the same way.
foreach(stems 2 4 5)
  set(graph ${CMAKE_CURRENT_SOURCE_DIR}/media/spleeter-${stems}stems.onnx)
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${graph})
  file(READ ${graph} graph_hex HEX)
  file(SIZE ${graph} graph_size)
  string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," graph_bytes "${graph_hex}")
  file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/SpleeterGraph${stems}.cpp.new
       "// Generated by CMake from media/spleeter-${stems}stems.onnx.\n#include <cstddef>\n\n"
       "extern const unsigned char kSpleeter${stems}Graph[] = {${graph_bytes}};\n"
       "extern const size_t kSpleeter${stems}GraphSize = ${graph_size};\n")
  configure_file(${CMAKE_CURRENT_BINARY_DIR}/SpleeterGraph${stems}.cpp.new ${CMAKE_CURRENT_BINARY_DIR}/SpleeterGraph${stems}.cpp COPYONLY)
  target_sources(montage_engine PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/SpleeterGraph${stems}.cpp)
endforeach()
# Bandit v2's graph without its weights (scripts/gen-bandit-graph.py), the same way.
set(graph ${CMAKE_CURRENT_SOURCE_DIR}/media/bandit-v2-eng.onnx)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${graph})
file(READ ${graph} graph_hex HEX)
file(SIZE ${graph} graph_size)
string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," graph_bytes "${graph_hex}")
file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/BanditGraph.cpp.new
     "// Generated by CMake from media/bandit-v2-eng.onnx.\n#include <cstddef>\n\n"
     "extern const unsigned char kBanditEngGraph[] = {${graph_bytes}};\n"
     "extern const size_t kBanditEngGraphSize = ${graph_size};\n")
configure_file(${CMAKE_CURRENT_BINARY_DIR}/BanditGraph.cpp.new ${CMAKE_CURRENT_BINARY_DIR}/BanditGraph.cpp COPYONLY)
target_sources(montage_engine PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/BanditGraph.cpp)
# Conv-TasNet's graph for two speakers without its weights (scripts/gen-convtasnet-graph.py), the same way.
set(graph ${CMAKE_CURRENT_SOURCE_DIR}/media/convtasnet-libri2mix-16k.onnx)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${graph})
file(READ ${graph} graph_hex HEX)
file(SIZE ${graph} graph_size)
string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," graph_bytes "${graph_hex}")
file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/ConvTasNetGraph.cpp.new
     "// Generated by CMake from media/convtasnet-libri2mix-16k.onnx.\n#include <cstddef>\n\n"
     "extern const unsigned char kConvTasNetGraph[] = {${graph_bytes}};\n"
     "extern const size_t kConvTasNetGraphSize = ${graph_size};\n")
configure_file(${CMAKE_CURRENT_BINARY_DIR}/ConvTasNetGraph.cpp.new ${CMAKE_CURRENT_BINARY_DIR}/ConvTasNetGraph.cpp COPYONLY)
target_sources(montage_engine PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/ConvTasNetGraph.cpp)
# AP-BWE's graph without its weights (scripts/gen-apbwe-graph.py), the same way.
set(graph ${CMAKE_CURRENT_SOURCE_DIR}/media/apbwe.onnx)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${graph})
file(READ ${graph} graph_hex HEX)
file(SIZE ${graph} graph_size)
string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," graph_bytes "${graph_hex}")
file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/ApBweGraph.cpp.new
     "// Generated by CMake from media/apbwe.onnx.\n#include <cstddef>\n\n"
     "extern const unsigned char kApBweGraph[] = {${graph_bytes}};\n"
     "extern const size_t kApBweGraphSize = ${graph_size};\n")
configure_file(${CMAKE_CURRENT_BINARY_DIR}/ApBweGraph.cpp.new ${CMAKE_CURRENT_BINARY_DIR}/ApBweGraph.cpp COPYONLY)
target_sources(montage_engine PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/ApBweGraph.cpp)
# Video Depth Anything Small's graphs without their weights (scripts/gen-vda-graph.py), the same way.
set(vda_cpp "// Generated by CMake from media/vda-small-*.onnx.\n#include <cstddef>\n\n")
foreach(part Encoder:encoder Temporal:temporal Decoder:decoder)
  string(REPLACE ":" ";" part "${part}")
  list(GET part 0 symbol)
  list(GET part 1 file)
  set(graph ${CMAKE_CURRENT_SOURCE_DIR}/media/vda-small-${file}.onnx)
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${graph})
  file(READ ${graph} graph_hex HEX)
  file(SIZE ${graph} graph_size)
  string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," graph_bytes "${graph_hex}")
  string(APPEND vda_cpp "extern const unsigned char kVda${symbol}Graph[] = {${graph_bytes}};\n"
                        "extern const size_t kVda${symbol}GraphSize = ${graph_size};\n")
endforeach()
file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/VdaGraphs.cpp.new "${vda_cpp}")
configure_file(${CMAKE_CURRENT_BINARY_DIR}/VdaGraphs.cpp.new ${CMAKE_CURRENT_BINARY_DIR}/VdaGraphs.cpp COPYONLY)
target_sources(montage_engine PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/VdaGraphs.cpp)
# The lip-sync networks without their weights (scripts/gen-lipsync-graphs.py), the same way.
set(lipsync_cpp "// Generated by CMake from media/lipsync-*.onnx.\n#include <cstddef>\n\n")
foreach(part Unet:unet VaeEncoder:vae-encoder VaeDecoder:vae-decoder Audio:audio)
  string(REPLACE ":" ";" part "${part}")
  list(GET part 0 symbol)
  list(GET part 1 file)
  set(graph ${CMAKE_CURRENT_SOURCE_DIR}/media/lipsync-${file}.onnx)
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${graph})
  file(READ ${graph} graph_hex HEX)
  file(SIZE ${graph} graph_size)
  string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," graph_bytes "${graph_hex}")
  string(APPEND lipsync_cpp "extern const unsigned char kLipSync${symbol}Graph[] = {${graph_bytes}};\n"
                            "extern const size_t kLipSync${symbol}GraphSize = ${graph_size};\n")
endforeach()
file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/LipSyncGraphs.cpp.new "${lipsync_cpp}")
configure_file(${CMAKE_CURRENT_BINARY_DIR}/LipSyncGraphs.cpp.new ${CMAKE_CURRENT_BINARY_DIR}/LipSyncGraphs.cpp COPYONLY)
target_sources(montage_engine PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/LipSyncGraphs.cpp)
if(MONTAGE_WITH_WHISPER)
  target_link_libraries(montage_engine PRIVATE whisper)
  target_compile_definitions(montage_engine PUBLIC MONTAGE_WITH_WHISPER)
endif()
if(MONTAGE_WITH_LLAMA)
  target_link_libraries(montage_engine PRIVATE llama)
  target_compile_definitions(montage_engine PUBLIC MONTAGE_WITH_LLAMA)
endif()

add_executable(montage-cli cli/main.cpp)
target_link_libraries(montage-cli PRIVATE montage_engine Qt6::Network)  # (its NMOS node's addresses)
if(MONTAGE_BUILD_APP)
  # `montage-cli mcp --live`: the stdio bridge to a running app's agent link (app/LiveBridge).
  target_sources(montage-cli PRIVATE app/LiveBridge.cpp app/LiveBridge.h)
  target_compile_definitions(montage-cli PRIVATE MONTAGE_LIVE_BRIDGE=1)
endif()
montage_copy_runtime(montage-cli)
set_target_properties(montage-cli PROPERTIES AUTOMOC OFF)
install(TARGETS montage-cli RUNTIME DESTINATION bin)

if(MONTAGE_BUILD_APP)
  add_subdirectory(app)
endif()

# Loads plugin files in a separate process while scanning (crash isolation).
# Built next to the editor so the app finds it beside itself.
add_executable(montage-plugin-probe tools/plugin_probe.cpp)
target_link_libraries(montage-plugin-probe PRIVATE montage_engine)
montage_copy_runtime(montage-plugin-probe)
set_target_properties(montage-plugin-probe PROPERTIES AUTOMOC OFF
  RUNTIME_OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/app)
install(TARGETS montage-plugin-probe RUNTIME DESTINATION bin)

# Runs plug-ins in processes of their own while Montage uses them (audio/PluginHost.h), beside the editor as the probe is.
add_executable(montage-pluginhost tools/plugin_host.cpp)
target_link_libraries(montage-pluginhost PRIVATE montage_engine)
montage_copy_runtime(montage-pluginhost)
set_target_properties(montage-pluginhost PROPERTIES AUTOMOC OFF
  RUNTIME_OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/app)
install(TARGETS montage-pluginhost RUNTIME DESTINATION bin)

# Montage's own Python (automation/PythonHost.h, src/tools/montage_python.cpp), beside the editor as the probe is. Not
# installed yet: a package would need Python's standard library beside it.
if(MONTAGE_WITH_EMBEDDED_PYTHON)
  add_executable(montage-python tools/montage_python.cpp)
  target_link_libraries(montage-python PRIVATE Python3::Python)
  target_compile_definitions(montage-python PRIVATE MONTAGE_PYTHON_HOME="${MONTAGE_PYTHON_HOME}")
  set_target_properties(montage-python PROPERTIES AUTOMOC OFF AUTOUIC OFF AUTORCC OFF
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/app)
endif()

# Linux: the desktop entry, AppStream description, icons and project file type that menus and software centres read,
# and Montage's own licences, all under share; the programs find libraries a package puts in lib beside bin, and those
# they were linked with elsewhere (as ONNX Runtime in /opt). scripts/package-linux.sh starts its bundle from this.
if(UNIX AND NOT APPLE)
  set(MONTAGE_PROGRAMS montage-cli montage-plugin-probe montage-pluginhost)
  if(TARGET montage)
    list(APPEND MONTAGE_PROGRAMS montage)
  endif()
  set_target_properties(${MONTAGE_PROGRAMS} PROPERTIES INSTALL_RPATH "$ORIGIN/../lib" INSTALL_RPATH_USE_LINK_PATH ON)
  if(TARGET montage)
    set(MONTAGE_LINUX_DIR ${PROJECT_SOURCE_DIR}/packaging/linux)
    install(FILES ${MONTAGE_LINUX_DIR}/com.simonlowes.montage.desktop DESTINATION share/applications)
    install(FILES ${MONTAGE_LINUX_DIR}/com.simonlowes.montage.metainfo.xml DESTINATION share/metainfo)
    install(FILES ${MONTAGE_LINUX_DIR}/com.simonlowes.montage.mime.xml DESTINATION share/mime/packages
      RENAME com.simonlowes.montage.xml)
    foreach(size 16 24 32 48 64 128 256 512)
      install(FILES ${MONTAGE_LINUX_DIR}/icons/montage-${size}.png DESTINATION share/icons/hicolor/${size}x${size}/apps
        RENAME com.simonlowes.montage.png)
    endforeach()
  endif()
  install(FILES ${PROJECT_SOURCE_DIR}/LICENSE ${PROJECT_SOURCE_DIR}/LICENSE-EXCEPTION ${PROJECT_SOURCE_DIR}/THIRD_PARTY_NOTICES.md
    DESTINATION share/montage/licenses/montage)
  install(DIRECTORY ${PROJECT_SOURCE_DIR}/LICENSES DESTINATION share/montage/licenses/montage)
endif()
