// Web build, browser page: the current memory buffer for the page (it changes when the memory grows).
Module['pes6Memory'] = function () { return wasmMemory.buffer; };
