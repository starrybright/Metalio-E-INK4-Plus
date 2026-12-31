# Book parsing and reading sessions

[中文](README_zn.md) | **English**

This module recognizes TXT, EPUB, MOBI, FB2 and `.ebook`, and provides navigation, text, covers, pagination, bookmarks and reading positions. See the [device guide](../../../docs/device-guide.md#reading) for user operations.

## Formats and encodings

FB2 uses the case-insensitive `.fb2` extension. Supported encodings are UTF-8, BOM-marked UTF-16LE/BE, and XML-declared Windows-1251 or CP1251. Undeclared input uses UTF-8. Unsupported encodings produce a format error. Compressed `.fb2.zip`, `.fbz` and FB3 are not opened as FB2.

`Fb2Document` scans metadata, source ranges and embedded image locations when opening a book. It does not load the complete XML or Base64 image into memory. Title, authors and language come from `title-info`; nested sections retain their navigation depth. Subsequent reads use non-overlapping source byte ranges and emit UTF-8 `ContentBlock` fragments, reusing `BookSession` pagination, structure caches, progress and bookmarks.

Paragraphs, section titles, verse lines, quotation text and table-cell text are retained. Inline emphasis retains its text; table cells appear as paragraphs. Full print styling is not reproduced. Notes in additional bodies follow the main body; interactive footnote popups and link navigation are not provided. Embedded baseline JPEG and PNG covers and illustrations feed the shared image decoders through a bounded Base64 stream. External images are not fetched.

Files must be smaller than 2 GiB, with XML nesting limited to 128 levels. Source ranges, contents entries and image indexes each allow up to 16,384 entries, subject to available memory. Metadata fields and individual contents labels retain at most 2,048 bytes; body text uses bounded fragments. DTDs, external entities, invalid encodings and incomplete documents are rejected. Opening, body reads and image decoding follow existing cancellation, storage-transaction and SD-detachment rules. Reattachment checks source size and modification time.

## Russian text

Book encoding and system language are independent. Russian books remain readable with Chinese or English UI selected. Horizontal text prefers whole Russian words. Words wider than a complete line break at Unicode character boundaries without adding syllable hyphens. `Ё` and `ё` follow the same rules as other Russian letters.

The 25px and 30px system Flash font variants contain Russian letters. Corresponding MiSans `.ef` reader fonts consult the main font on missing glyphs and retain its extension fallback. Other sizes need suitable source or extension fonts. On-device TTF/OTF conversion adds the Russian alphabet to both the built-in character set and SD card templates, skipping glyphs absent from the source font. See [fonts and fallback](../../../docs/ui-font-extension.md).

## State and resources

`ChapterDocument` provides metadata, contents, text streams and image access for EPUB, MOBI and FB2. `HtmlDocument` parses HTML for EPUB and MOBI. FB2 emits content blocks directly. EBOOK and TXT retain their existing readers. Format enum values participate in persisted identity checks; new values are appended without changing existing numbers.

`BookSession` owns the document and cross-chapter state. Navigation cursors borrow immutable source-session structures. Existing locks, task generations and cancellation coordinate reads and pagination, and the UI thread publishes background results. FB2 holds no long-lived source handle. Scans and image reads open and close their own files. See [reader scheduling](../../../docs/ui-scheduling.md) for caching and power-state coordination.
