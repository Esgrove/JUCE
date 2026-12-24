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

#if JUCE_USE_FLAC

#define FLAC__NO_DLL 1

#if ! defined (JUCE_INCLUDE_FLAC_CODE) || JUCE_INCLUDE_FLAC_CODE
 extern "C"
 {
     #include "flac/all.h"
 }
#else
 extern "C"
 {
     #include JUCE_FLAC_INCLUDE_PATH
 }
#endif

//==============================================================================
static const char* const flacFormatName = "FLAC file";

static const char* const flacVorbisCommentCountMetadataKey = "juce_flac_vorbis_comment_count";
static const char* const flacVorbisCommentMetadataPrefix = "juce_flac_vorbis_comment_";
static const char* const flacPictureCountMetadataKey = "juce_flac_picture_count";
static const char* const flacPictureMetadataPrefix = "juce_flac_picture_";

static String getFlacVorbisCommentMetadataKey (int index)
{
    return flacVorbisCommentMetadataPrefix + String (index);
}

static String getFlacPictureMetadataKey (int index, StringRef suffix)
{
    return flacPictureMetadataPrefix + String (index) + "_" + suffix;
}

static bool isFlacInternalMetadataKey (const String& key)
{
    return key == flacVorbisCommentCountMetadataKey || key == flacPictureCountMetadataKey
        || key.startsWith (flacVorbisCommentMetadataPrefix) || key.startsWith (flacPictureMetadataPrefix);
}

static String getMetadataValueOrDefault (const StringMap& metadataValues, const String& key, const String& fallback = {})
{
    const auto iter = metadataValues.find (key);
    return iter != metadataValues.cend() ? iter->second : fallback;
}

struct FlacMetadataBlockStorage
{
    FLAC__StreamMetadata block {};
    std::vector<FLAC__StreamMetadata_VorbisComment_Entry> vorbisCommentEntries;
    std::vector<MemoryBlock> ownedBuffers;

    FlacMetadataBlockStorage()
    {
        zerostruct (block);
    }
};

static MemoryBlock makeNullTerminatedUtf8Buffer (const String& text)
{
    const auto* utf8 = text.toRawUTF8();
    return { utf8, strlen (utf8) + 1u };
}

static MemoryBlock makeNullTerminatedBinaryBuffer (const void* data, size_t size)
{
    MemoryBlock buffer (size + 1u, true);

    if (size > 0)
        memcpy (buffer.getData(), data, size);

    return buffer;
}

static bool decodeBase64ToBlock (const String& encoded, MemoryBlock& destination)
{
    MemoryOutputStream decoded;

    if (! Base64::convertFromBase64 (decoded, encoded))
        return false;

    destination = decoded.getMemoryBlock();
    return true;
}

static uint32 getVorbisCommentBlockLength (const FlacMetadataBlockStorage& blockStorage)
{
    auto length = (uint32) sizeof (FLAC__uint32)
                + blockStorage.block.data.vorbis_comment.vendor_string.length
                + (uint32) sizeof (FLAC__uint32);

    for (const auto& entry : blockStorage.vorbisCommentEntries)
        length += (uint32) sizeof (FLAC__uint32) + entry.length;

    return length;
}

static FlacMetadataBlockStorage createVorbisCommentBlock (const StringMap& metadataValues)
{
    FlacMetadataBlockStorage blockStorage;
    blockStorage.block.type = FLAC__METADATA_TYPE_VORBIS_COMMENT;

    const auto commentCount = getMetadataValueOrDefault (metadataValues, flacVorbisCommentCountMetadataKey).getIntValue();

    for (int index = 0; index < commentCount; ++index)
    {
        MemoryBlock decodedComment;

        if (! decodeBase64ToBlock (getMetadataValueOrDefault (metadataValues, getFlacVorbisCommentMetadataKey (index)),
                                   decodedComment)
            || decodedComment.getSize() == 0)
            continue;

        blockStorage.ownedBuffers.push_back (makeNullTerminatedBinaryBuffer (decodedComment.getData(), decodedComment.getSize()));

        FLAC__StreamMetadata_VorbisComment_Entry entry {};
        entry.length = (FLAC__uint32) decodedComment.getSize();
        entry.entry = static_cast<FLAC__byte*> (blockStorage.ownedBuffers.back().getData());
        blockStorage.vorbisCommentEntries.push_back (entry);
    }

    blockStorage.block.data.vorbis_comment.num_comments = (FLAC__uint32) blockStorage.vorbisCommentEntries.size();
    blockStorage.block.data.vorbis_comment.comments = blockStorage.vorbisCommentEntries.empty() ? nullptr : blockStorage.vorbisCommentEntries.data();
    blockStorage.block.length = getVorbisCommentBlockLength (blockStorage);
    return blockStorage;
}

static uint32 getPictureBlockLength (const FLAC__StreamMetadata_Picture& picture)
{
    const auto mimeLength = picture.mime_type != nullptr ? (uint32) strlen (picture.mime_type) : 0u;
    const auto descriptionLength = picture.description != nullptr
                                 ? (uint32) strlen (reinterpret_cast<const char*> (picture.description))
                                 : 0u;

    return 8u * (uint32) sizeof (FLAC__uint32) + mimeLength + descriptionLength + picture.data_length;
}

static bool addPictureBlock (std::vector<FlacMetadataBlockStorage>& blocks, const StringMap& metadataValues, int index)
{
    const auto dataKey = getFlacPictureMetadataKey (index, "data");
    MemoryBlock imageData;

    if (! decodeBase64ToBlock (getMetadataValueOrDefault (metadataValues, dataKey), imageData)
        || imageData.getSize() == 0)
        return false;

    FlacMetadataBlockStorage blockStorage;
    blockStorage.block.type = FLAC__METADATA_TYPE_PICTURE;

    blockStorage.ownedBuffers.push_back (makeNullTerminatedUtf8Buffer (
        getMetadataValueOrDefault (metadataValues, getFlacPictureMetadataKey (index, "mime"))));
    blockStorage.ownedBuffers.push_back (makeNullTerminatedUtf8Buffer (
        getMetadataValueOrDefault (metadataValues, getFlacPictureMetadataKey (index, "description"))));
    blockStorage.ownedBuffers.push_back (MemoryBlock (imageData));

    auto& picture = blockStorage.block.data.picture;
    picture.type = (FLAC__StreamMetadata_Picture_Type)
        getMetadataValueOrDefault (metadataValues, getFlacPictureMetadataKey (index, "type")).getIntValue();
    picture.mime_type = static_cast<char*> (blockStorage.ownedBuffers[0].getData());
    picture.description = static_cast<FLAC__byte*> (blockStorage.ownedBuffers[1].getData());
    picture.width = (FLAC__uint32)
        getMetadataValueOrDefault (metadataValues, getFlacPictureMetadataKey (index, "width")).getIntValue();
    picture.height = (FLAC__uint32)
        getMetadataValueOrDefault (metadataValues, getFlacPictureMetadataKey (index, "height")).getIntValue();
    picture.depth = (FLAC__uint32)
        getMetadataValueOrDefault (metadataValues, getFlacPictureMetadataKey (index, "depth")).getIntValue();
    picture.colors = (FLAC__uint32)
        getMetadataValueOrDefault (metadataValues, getFlacPictureMetadataKey (index, "colors")).getIntValue();
    picture.data_length = (FLAC__uint32) imageData.getSize();
    picture.data = static_cast<FLAC__byte*> (blockStorage.ownedBuffers[2].getData());
    blockStorage.block.length = getPictureBlockLength (picture);
    blocks.push_back (std::move (blockStorage));
    return true;
}

static std::vector<FlacMetadataBlockStorage> createFlacMetadataBlocks (const StringMap& metadataValues)
{
    std::vector<FlacMetadataBlockStorage> blocks;

    if (getMetadataValueOrDefault (metadataValues, flacVorbisCommentCountMetadataKey).getIntValue() > 0)
        blocks.push_back (createVorbisCommentBlock (metadataValues));

    const auto pictureCount = getMetadataValueOrDefault (metadataValues, flacPictureCountMetadataKey).getIntValue();

    for (int index = 0; index < pictureCount; ++index)
        addPictureBlock (blocks, metadataValues, index);

    return blocks;
}

template <typename Item>
auto emptyRange (Item item) { return Range<Item>::emptyRange (item); }

//==============================================================================
class FlacReader final : public AudioFormatReader
{
public:
    FlacReader (InputStream* in)  : AudioFormatReader (in, flacFormatName)
    {
        lengthInSamples = 0;
        decoder = FLAC__stream_decoder_new();

        FLAC__stream_decoder_set_metadata_respond (decoder, FLAC__METADATA_TYPE_VORBIS_COMMENT);
        FLAC__stream_decoder_set_metadata_respond (decoder, FLAC__METADATA_TYPE_PICTURE);

        ok = FLAC__stream_decoder_init_stream (decoder,
                                               readCallback_, seekCallback_, tellCallback_, lengthCallback_,
                                               eofCallback_, writeCallback_, metadataCallback_, errorCallback_,
                                               this) == FLAC__STREAM_DECODER_INIT_STATUS_OK;

        if (ok)
        {
            resetFlacMetadataValues();
            FLAC__stream_decoder_process_until_end_of_metadata (decoder);

            if (lengthInSamples == 0 && sampleRate > 0)
            {
                // the length hasn't been stored in the metadata, so we'll need to
                // work it out the length the hard way, by scanning the whole file
                scanningForLength = true;
                FLAC__stream_decoder_process_until_end_of_stream (decoder);
                scanningForLength = false;
                auto tempLength = lengthInSamples;

                FLAC__stream_decoder_reset (decoder);
                resetFlacMetadataValues();
                FLAC__stream_decoder_process_until_end_of_metadata (decoder);
                lengthInSamples = tempLength;
            }
            else if (lengthInSamples > 0 && ! (decodeNextFrame() && decodeUpTo (lengthInSamples - 1)))
            {
                // The file ends before the length that its header states
                damage.statedLengthInSamples = lengthInSamples;
                lengthInSamples = bufferedRange.getEnd();
            }

            // Only count the damage that affects the samples that are read from here on
            endOfKnownDamage = 0;
            damage.numSilencedSections = 0;
            damage.firstSilencedSample = -1;
        }
    }

    ~FlacReader() override
    {
        FLAC__stream_decoder_delete (decoder);
    }

    void useMetadata (const FLAC__StreamMetadata_StreamInfo& info)
    {
        sampleRate = info.sample_rate;
        bitsPerSample = info.bits_per_sample;
        lengthInSamples = (int64) info.total_samples;
        numChannels = info.channels;

        reservoir.setSize ((int) numChannels, 2 * (int) info.max_blocksize, false, false, true);
    }

    void useMetadataBlock (const FLAC__StreamMetadata& metadata)
    {
        switch (metadata.type)
        {
            case FLAC__METADATA_TYPE_STREAMINFO:       useMetadata (metadata.data.stream_info); break;
            case FLAC__METADATA_TYPE_VORBIS_COMMENT:   storeVorbisCommentMetadata (metadata.data.vorbis_comment); break;
            case FLAC__METADATA_TYPE_PICTURE:          storePictureMetadata (metadata.data.picture); break;
            case FLAC__METADATA_TYPE_PADDING:
            case FLAC__METADATA_TYPE_APPLICATION:
            case FLAC__METADATA_TYPE_SEEKTABLE:
            case FLAC__METADATA_TYPE_CUESHEET:
            case FLAC__METADATA_TYPE_UNDEFINED:
            case FLAC__MAX_METADATA_TYPE:
            default:                                                  break;
        }
    }

    void resetFlacMetadataValues()
    {
        for (int index = metadataValues.size(); --index >= 0;)
            if (isFlacInternalMetadataKey (metadataValues.getAllKeys()[index]))
                metadataValues.remove (index);

        flacPictureMetadataIndex = 0;
    }

    void storeVorbisCommentMetadata (const FLAC__StreamMetadata_VorbisComment& vorbisComment)
    {
        metadataValues.set (flacVorbisCommentCountMetadataKey, String ((int) vorbisComment.num_comments));

        for (FLAC__uint32 index = 0; index < vorbisComment.num_comments; ++index)
        {
            const auto& entry = vorbisComment.comments[index];
            metadataValues.set (getFlacVorbisCommentMetadataKey ((int) index),
                                Base64::toBase64 (entry.entry, (size_t) entry.length));
        }
    }

    void storePictureMetadata (const FLAC__StreamMetadata_Picture& picture)
    {
        const auto pictureIndex = flacPictureMetadataIndex++;

        metadataValues.set (flacPictureCountMetadataKey, String (flacPictureMetadataIndex));
        metadataValues.set (getFlacPictureMetadataKey (pictureIndex, "type"), String ((int) picture.type));
        metadataValues.set (getFlacPictureMetadataKey (pictureIndex, "mime"),
                            picture.mime_type != nullptr ? String::fromUTF8 (picture.mime_type) : String());
        metadataValues.set (getFlacPictureMetadataKey (pictureIndex, "description"),
                            picture.description != nullptr ? String::fromUTF8 (reinterpret_cast<const char*> (picture.description))
                                                          : String());
        metadataValues.set (getFlacPictureMetadataKey (pictureIndex, "width"), String ((int) picture.width));
        metadataValues.set (getFlacPictureMetadataKey (pictureIndex, "height"), String ((int) picture.height));
        metadataValues.set (getFlacPictureMetadataKey (pictureIndex, "depth"), String ((int) picture.depth));
        metadataValues.set (getFlacPictureMetadataKey (pictureIndex, "colors"), String ((int) picture.colors));
        metadataValues.set (getFlacPictureMetadataKey (pictureIndex, "data"),
                            Base64::toBase64 (picture.data, (size_t) picture.data_length));
    }

    bool readSamples (int* const* destSamples, int numDestChannels, int startOffsetInDestBuffer,
                      int64 startSampleInFile, int numSamples) override
    {
        if (! ok)
            return false;

        auto rangeToRead = Range<int64>::withStartAndLength (startSampleInFile, numSamples);
        const auto end = jmin (rangeToRead.getEnd(), lengthInSamples);

        while (rangeToRead.getStart() < end)
        {
            const auto position = rangeToRead.getStart();
            const auto isBuffered = bufferedRange.contains (position);

            if (! isBuffered && ! silencedRange.contains (position))
            {
                if (! decodeUpTo (position))
                    break;

                continue;
            }

            const auto section = (isBuffered ? bufferedRange : silencedRange).getIntersectionWith ({ position, end });
            const auto writePos = startOffsetInDestBuffer + (int) (position - startSampleInFile);
            const auto numBytes = (size_t) section.getLength() * sizeof (int);

            for (int i = 0; i < numDestChannels; ++i)
            {
                if (destSamples[i] == nullptr)
                    continue;

                if (isBuffered && i < reservoir.getNumChannels())
                    memcpy (destSamples[i] + writePos, reservoir.getReadPointer (i, (int) (position - bufferedRange.getStart())), numBytes);
                else
                    zeromem (destSamples[i] + writePos, numBytes);
            }

            rangeToRead.setStart (section.getEnd());
        }

        if (rangeToRead.isEmpty())
            return true;

        for (int i = 0; i < numDestChannels; ++i)
            if (destSamples[i] != nullptr)
                zeromem (destSamples[i] + startOffsetInDestBuffer + (rangeToRead.getStart() - startSampleInFile),
                         (size_t) rangeToRead.getLength() * sizeof (int));

        // Reading beyond the end of the stream isn't an error
        return lengthInSamples <= rangeToRead.getStart();
    }

    /*  Decodes the frame that holds the given sample into the reservoir, or finds that this sample is missing from
        the stream, in which case it's in the silenced range afterwards.

        Returns false if the stream ends before that, and then leaves an empty buffered range at the end of its audio.
    */
    bool decodeUpTo (int64 position)
    {
        // Decoding the next frames is faster than seeking a short distance ahead
        constexpr int64 maxDistanceToSkip = 511;

        if ((position < bufferedRange.getEnd() || bufferedRange.getEnd() + maxDistanceToSkip < position)
             && ! seekToFrameBefore (position))
            return false;

        while (bufferedRange.getEnd() <= position)
            if (! decodeNextFrame())
                return false;

        return true;
    }

    /*  Moves the decoder to the frame that holds the given sample, or to an earlier one if that frame is damaged. */
    bool seekToFrameBefore (int64 position)
    {
        silencedRange = {};

        for (int64 distance = 0;; distance = jmax ((int64) 32768, distance * 2))
        {
            // had some problems with flac crashing if the read pos is aligned more
            // accurately than this. Probably fixed in newer versions of the library, though.
            const auto target = jmax ((int64) 0, position - distance) & ~511;

            bufferedRange = emptyRange (target);

            if (FLAC__stream_decoder_seek_absolute (decoder, (FLAC__uint64) (target + firstSampleNumber)))
                return true;

            // A failed seek leaves the decoder in a state that refuses all further calls
            FLAC__stream_decoder_flush (decoder);

            if (target == 0)
                break;
        }

        // Not even the first frame can be found by a seek, so look for the first one that can be decoded
        const auto length = lengthInSamples;
        FLAC__stream_decoder_reset (decoder);
        resetFlacMetadataValues();
        FLAC__stream_decoder_process_until_end_of_metadata (decoder);
        lengthInSamples = length;
        bufferedRange = {};

        return decodeNextFrame();
    }

    /*  Decodes the frame after the buffered range.
        If frames are missing in between, their samples become the silenced range.
        Returns false at the end of the stream, and then leaves an empty range at the end of the last frame.
    */
    bool decodeNextFrame()
    {
        const auto expectedStart = bufferedRange.getEnd();
        bufferedRange = emptyRange (expectedStart);
        silencedRange = {};

        // The library can write silent frames in place of the ones that it lost before it writes the frame that it has
        // found, and there's a limit to how many it writes. Only the last frame that it writes stays in the reservoir,
        // and the position of that one tells how much is missing.
        if (! FLAC__stream_decoder_process_single (decoder) || bufferedRange.isEmpty())
        {
            bufferedRange = emptyRange (expectedStart);
            return false;
        }

        if (expectedStart < bufferedRange.getStart())
        {
            silencedRange = { expectedStart, bufferedRange.getStart() };

            if (endOfKnownDamage < silencedRange.getEnd())
            {
                endOfKnownDamage = silencedRange.getEnd();

                if (++damage.numSilencedSections == 1)
                    damage.firstSilencedSample = expectedStart;
            }
        }

        return true;
    }

    void useSamples (const FLAC__int32* const buffer[], int64 sampleNumber, int numChannelsInFrame, int numSamples)
    {
        // A file that was cut out of a longer one without encoding it again keeps the numbering of the original
        if (firstSampleNumber < 0)
            firstSampleNumber = sampleNumber;

        const auto startSample = sampleNumber - firstSampleNumber;

        if (scanningForLength)
        {
            lengthInSamples = startSample + numSamples;
        }
        else
        {
            if (numSamples > reservoir.getNumSamples())
                reservoir.setSize ((int) numChannels, numSamples, false, false, true);

            auto bitsToShift = 32 - bitsPerSample;

            for (int i = 0; i < (int) numChannels; ++i)
            {
                // A frame may hold fewer channels than the stream header declares
                if (auto* src = i < numChannelsInFrame ? buffer[i] : nullptr)
                {
                    auto* dest = reinterpret_cast<int*> (reservoir.getWritePointer (i));

                    for (int j = 0; j < numSamples; ++j)
                        dest[j] = src[j] << bitsToShift;
                }
                else
                {
                    reservoir.clear (i, 0, numSamples);
                }
            }

            bufferedRange = Range<int64>::withStartAndLength (startSample, numSamples);
        }
    }

    //==============================================================================
    static FLAC__StreamDecoderReadStatus readCallback_ (const FLAC__StreamDecoder*, FLAC__byte buffer[], size_t* bytes, void* client_data)
    {
        *bytes = (size_t) static_cast<const FlacReader*> (client_data)->input->read (buffer, (int) *bytes);
        return FLAC__STREAM_DECODER_READ_STATUS_CONTINUE;
    }

    static FLAC__StreamDecoderSeekStatus seekCallback_ (const FLAC__StreamDecoder*, FLAC__uint64 absolute_byte_offset, void* client_data)
    {
        static_cast<const FlacReader*> (client_data)->input->setPosition ((int64) absolute_byte_offset);
        return FLAC__STREAM_DECODER_SEEK_STATUS_OK;
    }

    static FLAC__StreamDecoderTellStatus tellCallback_ (const FLAC__StreamDecoder*, FLAC__uint64* absolute_byte_offset, void* client_data)
    {
        *absolute_byte_offset = (uint64) static_cast<const FlacReader*> (client_data)->input->getPosition();
        return FLAC__STREAM_DECODER_TELL_STATUS_OK;
    }

    static FLAC__StreamDecoderLengthStatus lengthCallback_ (const FLAC__StreamDecoder*, FLAC__uint64* stream_length, void* client_data)
    {
        *stream_length = (uint64) static_cast<const FlacReader*> (client_data)->input->getTotalLength();
        return FLAC__STREAM_DECODER_LENGTH_STATUS_OK;
    }

    static FLAC__bool eofCallback_ (const FLAC__StreamDecoder*, void* client_data)
    {
        return static_cast<const FlacReader*> (client_data)->input->isExhausted();
    }

    static FLAC__StreamDecoderWriteStatus writeCallback_ (const FLAC__StreamDecoder*,
                                                          const FLAC__Frame* frame,
                                                          const FLAC__int32* const buffer[],
                                                          void* client_data)
    {
        // The decoder converts the frame numbers of streams with a fixed block size to sample numbers
        jassert (frame->header.number_type == FLAC__FRAME_NUMBER_TYPE_SAMPLE_NUMBER);

        static_cast<FlacReader*> (client_data)->useSamples (buffer, (int64) frame->header.number.sample_number,
                                                            (int) frame->header.channels, (int) frame->header.blocksize);
        return FLAC__STREAM_DECODER_WRITE_STATUS_CONTINUE;
    }

    static void metadataCallback_ (const FLAC__StreamDecoder*,
                                   const FLAC__StreamMetadata* metadata,
                                   void* client_data)
    {
        static_cast<FlacReader*> (client_data)->useMetadataBlock (*metadata);
    }

    static void errorCallback_ (const FLAC__StreamDecoder*, FLAC__StreamDecoderErrorStatus, void*)
    {
    }

private:
    FLAC__StreamDecoder* decoder;
    AudioBuffer<float> reservoir;
    Range<int64> bufferedRange, silencedRange;
    int64 firstSampleNumber = -1, endOfKnownDamage = 0;
    bool ok = false, scanningForLength = false;
    int flacPictureMetadataIndex = 0;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (FlacReader)
};


//==============================================================================
class FlacWriter final : public AudioFormatWriter
{
public:
    FlacWriter (OutputStream* out, double rate, uint32 numChans, uint32 bits,
                int qualityOptionIndex, const StringMap& metadata)
        : AudioFormatWriter (out, flacFormatName, rate, numChans, bits),
          streamStartPos (output != nullptr ? jmax (output->getPosition(), 0ll) : 0ll)
    {
        encoder = FLAC__stream_encoder_new();

        if (qualityOptionIndex > 0)
            FLAC__stream_encoder_set_compression_level (encoder, (uint32) jmin (8, qualityOptionIndex));

        FLAC__stream_encoder_set_do_mid_side_stereo (encoder, numChannels == 2);
        FLAC__stream_encoder_set_loose_mid_side_stereo (encoder, numChannels == 2);
        FLAC__stream_encoder_set_channels (encoder, numChannels);
        FLAC__stream_encoder_set_bits_per_sample (encoder, jmin ((unsigned int) 24, bitsPerSample));
        FLAC__stream_encoder_set_sample_rate (encoder, (unsigned int) sampleRate);
        FLAC__stream_encoder_set_blocksize (encoder, 0);
        FLAC__stream_encoder_set_do_escape_coding (encoder, true);

        auto metadataBlocks = createFlacMetadataBlocks (metadata);
        std::vector<FLAC__StreamMetadata*> metadataBlockPointers;
        metadataBlockPointers.reserve (metadataBlocks.size());

        for (auto& block : metadataBlocks)
            metadataBlockPointers.push_back (&block.block);

        if (! metadataBlockPointers.empty()
            && ! FLAC__stream_encoder_set_metadata (encoder, metadataBlockPointers.data(),
                                                    (uint32) metadataBlockPointers.size()))
            return;

        ok = FLAC__stream_encoder_init_stream (encoder,
                                               encodeWriteCallback, encodeSeekCallback,
                                               encodeTellCallback, encodeMetadataCallback,
                                               this) == FLAC__STREAM_ENCODER_INIT_STATUS_OK;
    }

    ~FlacWriter() override
    {
        if (ok)
        {
            FLAC__stream_encoder_finish (encoder);
            output->flush();
        }
        else
        {
            output = nullptr; // to stop the base class deleting this, as it needs to be returned
                              // to the caller of createWriter()
        }

        FLAC__stream_encoder_delete (encoder);
    }

    //==============================================================================
    bool write (const int** samplesToWrite, int numSamples) override
    {
        if (! ok)
            return false;

        HeapBlock<int*> channels;
        HeapBlock<int> temp;
        auto bitsToShift = 32 - (int) bitsPerSample;

        if (bitsToShift > 0)
        {
            temp.malloc (numChannels * (size_t) numSamples);
            channels.calloc (numChannels + 1);

            for (unsigned int i = 0; i < numChannels; ++i)
            {
                if (samplesToWrite[i] == nullptr)
                    break;

                auto* destData = temp.get() + i * (size_t) numSamples;
                channels[i] = destData;

                for (int j = 0; j < numSamples; ++j)
                    destData[j] = (samplesToWrite[i][j] >> bitsToShift);
            }

            samplesToWrite = const_cast<const int**> (channels.get());
        }

        return FLAC__stream_encoder_process (encoder, (const FLAC__int32**) samplesToWrite, (unsigned) numSamples) != 0;
    }

    bool writeData (const void* const data, const int size) const
    {
        return output->write (data, (size_t) size);
    }

    static void packUint32 (FLAC__uint32 val, FLAC__byte* b, const int bytes)
    {
        b += bytes;

        for (int i = 0; i < bytes; ++i)
        {
            *(--b) = (FLAC__byte) (val & 0xff);
            val >>= 8;
        }
    }

    void writeMetaData (const FLAC__StreamMetadata* metadata)
    {
        auto& info = metadata->data.stream_info;

        unsigned char buffer[FLAC__STREAM_METADATA_STREAMINFO_LENGTH];
        const unsigned int channelsMinus1 = info.channels - 1;
        const unsigned int bitsMinus1 = info.bits_per_sample - 1;

        packUint32 (info.min_blocksize, buffer, 2);
        packUint32 (info.max_blocksize, buffer + 2, 2);
        packUint32 (info.min_framesize, buffer + 4, 3);
        packUint32 (info.max_framesize, buffer + 7, 3);
        buffer[10] = (uint8) ((info.sample_rate >> 12) & 0xff);
        buffer[11] = (uint8) ((info.sample_rate >> 4) & 0xff);
        buffer[12] = (uint8) (((info.sample_rate & 0x0f) << 4) | (channelsMinus1 << 1) | (bitsMinus1 >> 4));
        buffer[13] = (FLAC__byte) (((bitsMinus1 & 0x0f) << 4) | (unsigned int) ((info.total_samples >> 32) & 0x0f));
        packUint32 ((FLAC__uint32) info.total_samples, buffer + 14, 4);
        memcpy (buffer + 18, info.md5sum, 16);

        [[maybe_unused]] const bool seekOk = output->setPosition (streamStartPos + 4);

        // if this fails, you've given it an output stream that can't seek! It needs
        // to be able to seek back to write the header
        jassert (seekOk);

        output->writeIntBigEndian (FLAC__STREAM_METADATA_STREAMINFO_LENGTH);
        output->write (buffer, FLAC__STREAM_METADATA_STREAMINFO_LENGTH);
    }

    //==============================================================================
    static FLAC__StreamEncoderWriteStatus encodeWriteCallback (const FLAC__StreamEncoder*,
                                                               const FLAC__byte buffer[],
                                                               size_t bytes,
                                                               unsigned int /*samples*/,
                                                               unsigned int /*current_frame*/,
                                                               void* client_data)
    {
        return static_cast<FlacWriter*> (client_data)->writeData (buffer, (int) bytes)
                ? FLAC__STREAM_ENCODER_WRITE_STATUS_OK
                : FLAC__STREAM_ENCODER_WRITE_STATUS_FATAL_ERROR;
    }

    static FLAC__StreamEncoderSeekStatus encodeSeekCallback (const FLAC__StreamEncoder*, FLAC__uint64, void*)
    {
        return FLAC__STREAM_ENCODER_SEEK_STATUS_UNSUPPORTED;
    }

    static FLAC__StreamEncoderTellStatus encodeTellCallback (const FLAC__StreamEncoder*, FLAC__uint64* absolute_byte_offset, void* client_data)
    {
        if (client_data == nullptr)
            return FLAC__STREAM_ENCODER_TELL_STATUS_UNSUPPORTED;

        *absolute_byte_offset = (FLAC__uint64) static_cast<FlacWriter*> (client_data)->output->getPosition();
        return FLAC__STREAM_ENCODER_TELL_STATUS_OK;
    }

    static void encodeMetadataCallback (const FLAC__StreamEncoder*, const FLAC__StreamMetadata* metadata, void* client_data)
    {
        static_cast<FlacWriter*> (client_data)->writeMetaData (metadata);
    }

    bool ok = false;

private:
    FLAC__StreamEncoder* encoder;
    int64 streamStartPos;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (FlacWriter)
};


//==============================================================================
FlacAudioFormat::FlacAudioFormat()  : AudioFormat (flacFormatName, ".flac") {}
FlacAudioFormat::~FlacAudioFormat() {}

Array<int> FlacAudioFormat::getPossibleSampleRates()
{
    return { 8000, 11025, 12000, 16000, 22050, 32000, 44100, 48000,
             88200, 96000, 176400, 192000, 352800, 384000 };
}

Array<int> FlacAudioFormat::getPossibleBitDepths()
{
    return { 16, 24 };
}

bool FlacAudioFormat::canDoStereo()     { return true; }
bool FlacAudioFormat::canDoMono()       { return true; }
bool FlacAudioFormat::isCompressed()    { return true; }

AudioFormatReader* FlacAudioFormat::createReaderFor (InputStream* in, const bool deleteStreamIfOpeningFails)
{
    std::unique_ptr<FlacReader> r (new FlacReader (in));

    if (r->sampleRate > 0)
        return r.release();

    if (! deleteStreamIfOpeningFails)
        r->input = nullptr;

    return nullptr;
}

std::unique_ptr<AudioFormatWriter> FlacAudioFormat::createWriterFor (std::unique_ptr<OutputStream>& streamToWriteTo,
                                                                     const AudioFormatWriterOptions& options)
{
    if (streamToWriteTo == nullptr || ! getPossibleBitDepths().contains (options.getBitsPerSample()))
        return nullptr;

    auto writer = std::make_unique<FlacWriter> (std::exchange (streamToWriteTo, {}).release(),
                                                options.getSampleRate(),
                                                (uint32) options.getNumChannels(),
                                                (uint32) options.getBitsPerSample(),
                                                options.getQualityOptionIndex(),
                                                options.getMetadataValues());

    if (! writer->ok)
        return nullptr;

    return writer;
}

StringArray FlacAudioFormat::getQualityOptions()
{
    return { "0 (Fastest)", "1", "2", "3", "4", "5 (Default)","6", "7", "8 (Highest quality)" };
}

//==============================================================================
#if JUCE_UNIT_TESTS

struct FlacAudioFormatTests final : public UnitTest
{
    FlacAudioFormatTests()  : UnitTest ("FLAC audio format tests", UnitTestCategories::audio) {}

    void runTest() override
    {
        testCase ("Channels that the stream header declares but the frames lack are silent", [&]
        {
            expectChannelsMissingFromFramesAreSilent (0);
        });

        testCase ("Channels that the frames lack are silent after a seek", [&]
        {
            // A read that starts inside a frame makes the decoder seek
            expectChannelsMissingFromFramesAreSilent (1000);
        });
    }

    void expectChannelsMissingFromFramesAreSilent (int64 readStart)
    {
        constexpr auto numSamplesInFile = 16384;
        constexpr auto numSamplesToRead = 512;
        constexpr auto amplitude = 0.5f;

        FlacAudioFormat format;
        MemoryBlock mono;

        {
            std::unique_ptr<OutputStream> out = std::make_unique<MemoryOutputStream> (mono, false);
            auto writer = format.createWriterFor (out, AudioFormatWriterOptions{}.withSampleRate (44100)
                                                                                 .withNumChannels (1)
                                                                                 .withBitsPerSample (16));
            AudioBuffer<float> source (1, numSamplesInFile);

            for (int i = 0; i < numSamplesInFile; ++i)
                source.setSample (0, i, amplitude * std::sin ((float) i * 0.1f));

            expect (writer != nullptr && writer->writeFromAudioSampleBuffer (source, 0, numSamplesInFile));
        }

        const auto read = [&] (const MemoryBlock& data, int expectedNumChannels) -> AudioBuffer<float>
        {
            const auto reader = rawToUniquePtr (format.createReaderFor (new MemoryInputStream (data, false), true));
            expect (reader != nullptr);

            if (reader == nullptr)
                return {};

            expectEquals ((int) reader->numChannels, expectedNumChannels);

            AudioBuffer<float> buffer ((int) reader->numChannels, numSamplesToRead);
            expect (reader->read (&buffer, 0, numSamplesToRead, readStart, true, true));
            return buffer;
        };

        const auto expected = read (mono, 1);
        expectEquals (expected.getNumSamples(), numSamplesToRead);

        if (expected.getNumSamples() != numSamplesToRead)
            return;

        expect (amplitude * 0.5f < expected.getMagnitude (0, numSamplesToRead));

        for (const auto numDeclaredChannels : { 2, 8 })
        {
            // The stream header holds one less than the channel count in bits 1 to 3 of this byte
            auto data = mono;
            auto& channelByte = static_cast<uint8*> (data.getData())[20];
            channelByte = (uint8) ((channelByte & ~0x0e) | ((numDeclaredChannels - 1) << 1));

            const auto buffer = read (data, numDeclaredChannels);
            expectEquals (buffer.getNumSamples(), numSamplesToRead);

            if (buffer.getNumSamples() != numSamplesToRead)
                continue;

            expect (std::equal (buffer.getReadPointer (0),
                                buffer.getReadPointer (0) + numSamplesToRead,
                                expected.getReadPointer (0)));

            for (int channel = 1; channel < buffer.getNumChannels(); ++channel)
                expectEquals (buffer.getMagnitude (channel, 0, numSamplesToRead), 0.0f);
        }
    }
};

static const FlacAudioFormatTests flacAudioFormatTests;

#endif

#endif

} // namespace juce
