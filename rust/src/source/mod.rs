//! Manga sources. None is built in: every source is a plugin the user installed (`plugin`).

use alloc::boxed::Box;
use alloc::string::String;
use alloc::vec::Vec;

use crate::model::*;

pub trait Source: Send + Sync {
    fn id(&self) -> &'static str;
    fn name(&self) -> &'static str;
    fn nsfw(&self) -> bool;
    fn filters(&self) -> Vec<FilterDef>;
    fn popular(&self, page: u32) -> Result<MangaPage>;
    fn latest(&self, page: u32) -> Result<MangaPage>;
    fn search(&self, page: u32, query: &str, filters: &FilterState) -> Result<MangaPage>;
    fn details(&self, manga_url: &str) -> Result<(MangaDetails, Vec<Chapter>)>;
    fn pages(&self, chapter_url: &str) -> Result<Vec<PageImage>>;
    /// Headers (UA, Referer, ...) an image download needs.
    fn image_headers(&self, image_url: &str) -> Vec<(String, String)>;
    /// Rate limit for image downloads (None = unlimited).
    fn image_rate(&self, _image_url: &str) -> Option<crate::ratelimit::Rate> {
        None
    }
    /// Image servers of this source want HTTP/1.1 only.
    fn force_http11(&self) -> bool {
        false
    }
}

pub fn all() -> Vec<Box<dyn Source>> {
    crate::plugin::sources()
}

pub fn get(id: &str) -> Option<Box<dyn Source>> {
    crate::plugin::get(id)
}
