// Coordinates probing, decoding, feeding frames/sound into the WASM worker, and running analysis.
import { frames, probe, sound, thumbnail } from './decode.js';

let mediaCounter = 1;

export async function ingestFiles(files, { engine, onTileUpdate, onEngineItem, onIdeasRefresh }) {
    const list = Array.from(files || []);
    let refreshedEarly = false;
    let ingestedAny = false;

    for (let idx = 0; idx < list.length; idx++) {
        const file = list[idx];
        const key = mediaCounter++;
        const enginePath = `/media/${key}/${file.name}`;
        const tile = {
            key,
            name: file.name,
            path: enginePath,
            file,
            role: file.__montageRole || null,
            status: 'reading',
            progress: 0.05,
            error: null,
            id: null,
            kind: null,
            duration: 0,
            codec: '',
            thumbUrl: null,
        };
        onTileUpdate(tile);

        const info = await probe(file);
        if (info.error) {
            tile.status = 'error';
            tile.error = info.error;
            tile.progress = 0;
            onTileUpdate(tile);
            continue;
        }

        tile.kind = info.kind;
        tile.role = tile.role || (info.kind === 'audio' ? 'music' : 'story');
        tile.duration = info.duration;
        tile.codec = info.codec || '';
        tile.width = info.width;
        tile.height = info.height;
        tile.fps = info.fps;
        tile.hasAudio = info.hasAudio;
        tile.thumbUrl = await thumbnail(file, info);
        tile.progress = 0.1;
        onTileUpdate(tile);

        const added = await engine.call('addMedia', JSON.stringify({
            path: enginePath,
            name: file.name,
            kind: info.kind,
            duration: info.duration,
            width: info.width,
            height: info.height,
            fps: info.fps,
            hasAudio: info.hasAudio,
        }));
        if (!added || added.ok === false) {
            tile.status = 'error';
            tile.error = added?.error || "This file can't be added";
            onTileUpdate(tile);
            continue;
        }
        tile.id = added.id;
        ingestedAny = true;
        onEngineItem(tile);

        // Offer ideas that need no analysis right away once for the first picture item in a batch.
        if (!refreshedEarly && list.length === 1 && (info.kind === 'video' || info.kind === 'still')) {
            refreshedEarly = true;
            await onIdeasRefresh?.();
        }

        try {
            if (info.kind === 'video' || info.kind === 'still') {
                tile.status = 'analysing';
                onTileUpdate(tile);
                await frames(file, info, async (times, rgba, frac) => {
                    await engine.call('addFrames', enginePath, times, rgba);
                    tile.progress = Math.max(tile.progress, 0.1 + frac * 0.7);
                    onTileUpdate(tile);
                });
            }

            if (info.hasAudio) {
                tile.status = 'analysing';
                tile.progress = Math.max(tile.progress, 0.8);
                onTileUpdate(tile);
                try {
                    const pcm = await sound(file);
                    await engine.call('setSound', enginePath, pcm);
                } catch {
                    // Sound decode failed — leave absent so engine reports plainly if needed.
                }
            }

            tile.progress = 0.92;
            onTileUpdate(tile);
            const result = await engine.call('analyse', tile.id);
            tile.analysis = result;
            tile.progress = 1;
            tile.status = 'ready';
            if (result?.failed && Object.keys(result.failed).length > 0 && (!result.done || result.done.length === 0)) {
                tile.error = Object.values(result.failed)[0];
            }
            onTileUpdate(tile);
        } catch {
            tile.status = 'error';
            tile.error = "This file can't be read";
            tile.progress = 0;
            onTileUpdate(tile);
        }
    }

    if (ingestedAny) {
        await onIdeasRefresh?.();
    }
}
