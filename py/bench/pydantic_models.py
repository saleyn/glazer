"""Pydantic models that mirror the corpus JSON Schemas, for benchmarking.

Pydantic validates Python types, not JSON Schema, so these are hand-written
equivalents of corpus/schemas/*.schema.json. They use strict mode, so 'true'
is not accepted as an integer, and TypedDicts, so keys not listed as required
may be absent and extra keys are ignored, as in JSON Schema. verdict_check.py
reports where these models disagree with jsonschema.
"""

from typing import Any, Literal

from annotated_types import Ge, Le, MaxLen, MinLen
from pydantic import BeforeValidator, TypeAdapter
from typing_extensions import Annotated, NotRequired, Required, TypedDict

def _integral(v: Any) -> Any:
    """JSON Schema's "integer" accepts any number with no fractional part, such as 1e300."""
    if type(v) is float and v.is_integer():
        return int(v)
    return v


JsonInt = Annotated[int, BeforeValidator(_integral)]
NonNegInt = Annotated[JsonInt, Ge(0)]
NonNegFloat = Annotated[float, Ge(0)]


# --- small ------------------------------------------------------------------
class Small(TypedDict):
    a: Required[JsonInt]
    b: Required[float]
    c: Required[bool]
    d: Required[Annotated[str, MinLen(1), MaxLen(100)]]

SmallList = list[Small]

# --- twitter ------------------------------------------------------------------
class TwUser(TypedDict, total=False):
    id: Required[NonNegInt]
    id_str: Required[str]
    name: Required[str]
    screen_name: Required[str]
    created_at: str
    description: str
    location: str
    followers_count: NonNegInt
    friends_count: NonNegInt
    favourites_count: NonNegInt
    listed_count: NonNegInt
    statuses_count: NonNegInt
    verified: bool
    protected: bool


class TwRetweetUser(TypedDict, total=False):
    id: Required[NonNegInt]
    id_str: Required[str]
    screen_name: Required[str]
    followers_count: NonNegInt


class TwRetweeted(TypedDict, total=False):
    id: Required[NonNegInt]
    id_str: Required[str]
    text: Required[str]
    retweet_count: NonNegInt
    favorite_count: NonNegInt
    retweeted: bool
    favorited: bool
    truncated: bool
    lang: str
    user: TwRetweetUser


class TwEntities(TypedDict, total=False):
    hashtags: list[Any]
    media: list[Any]
    symbols: list[Any]
    urls: list[Any]
    user_mentions: list[Any]


class TwMetadata(TypedDict, total=False):
    iso_language_code: str
    result_type: str


class TwStatus(TypedDict, total=False):
    id: Required[NonNegInt]
    id_str: Required[str]
    text: Required[str]
    created_at: Required[Annotated[str, MinLen(1)]]
    user: Required[TwUser]
    retweet_count: Required[NonNegInt]
    favorite_count: Required[NonNegInt]
    lang: Required[str]
    source: str
    truncated: bool
    favorited: bool
    retweeted: bool
    entities: TwEntities
    metadata: TwMetadata
    retweeted_status: TwRetweeted


class TwSearchMetadata(TypedDict, total=False):
    count: NonNegInt
    completed_in: NonNegFloat
    query: str
    since_id: NonNegInt
    max_id: NonNegInt


class Twitter(TypedDict, total=False):
    statuses: Required[list[TwStatus]]
    search_metadata: TwSearchMetadata


# --- openrtb ------------------------------------------------------------------
class RtbGeo(TypedDict, total=False):
    country: Annotated[str, MinLen(2)]
    lat: Annotated[float, Ge(-90), Le(90)]
    lon: Annotated[float, Ge(-180), Le(180)]
    region: str
    type: JsonInt
    zip: str


class RtbDevice(TypedDict, total=False):
    carrier: str
    connectiontype: Annotated[JsonInt, Ge(0), Le(7)]
    devicetype: NonNegInt
    geo: RtbGeo
    ifa: str
    ip: str
    ipv6: str
    language: str
    os: str
    ua: str


class RtbBanner(TypedDict, total=False):
    h: Annotated[JsonInt, Ge(1)]
    w: Annotated[JsonInt, Ge(1)]
    pos: NonNegInt


class RtbVideo(TypedDict, total=False):
    maxduration: NonNegInt
    minduration: NonNegInt
    mimes: list[str]
    placement: JsonInt
    protocols: list[JsonInt]


class RtbDeal(TypedDict, total=False):
    id: Required[str]
    bidfloor: NonNegFloat


class RtbPmp(TypedDict, total=False):
    private_auction: Annotated[Literal[0, 1], BeforeValidator(_integral)]
    deals: list[RtbDeal]


class RtbImp(TypedDict, total=False):
    id: Required[str]
    bidfloor: NonNegFloat
    banner: RtbBanner
    video: RtbVideo
    pmp: RtbPmp


class RtbRegs(TypedDict, total=False):
    coppa: Annotated[Literal[0, 1], BeforeValidator(_integral)]


class RtbPublisher(TypedDict, total=False):
    id: str


class RtbSite(TypedDict, total=False):
    cat: list[str]
    domain: str
    page: str
    publisher: RtbPublisher
    ref: str


class RtbUid(TypedDict, total=False):
    id: Required[str]


class RtbEid(TypedDict, total=False):
    source: str
    uids: list[RtbUid]


class RtbUserExt(TypedDict, total=False):
    eids: list[RtbEid]


class RtbUser(TypedDict, total=False):
    buyeruid: str
    id: str
    ext: RtbUserExt


class OpenRtb(TypedDict, total=False):
    id: Required[Annotated[str, MinLen(1)]]
    imp: Required[Annotated[list[RtbImp], MinLen(1)]]
    device: Required[RtbDevice]
    regs: RtbRegs
    site: RtbSite
    user: RtbUser


# Validate with ADAPTERS[name].validate_python(doc, strict=True).
ADAPTERS = {
    "small": TypeAdapter(SmallList),
    "twitter": TypeAdapter(Twitter),
    "twitter2": TypeAdapter(Twitter),
    "openrtb": TypeAdapter(OpenRtb),
    "esad": TypeAdapter(OpenRtb),
}
