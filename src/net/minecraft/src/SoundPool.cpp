#include "SoundPool.h"

#include <algorithm>
#include <cstring>
#include <stdexcept>

#include "java/String.h"
#include "java/Unicode.h"

SoundPool::SoundPool() :
	rand(),
#if defined(DSI_PLATFORM)
	scratch(jstring(), std::string()),
#else
	nameToSoundPoolEntriesMapping(),
	allSoundPoolEntries(),
#endif
	numberOfSoundPoolEntries(0),
	motionX(true)
{
}

SoundPool::~SoundPool()
{
#if !defined(DSI_PLATFORM)
	for (SoundPoolEntry *entry : allSoundPoolEntries)
		delete entry;

	allSoundPoolEntries.clear();
	nameToSoundPoolEntriesMapping.clear();
#endif
	numberOfSoundPoolEntries = 0;
}

#if defined(DSI_PLATFORM)
std::uint32_t SoundPool::addText(const char *s, std::size_t n)
{
	const std::uint32_t at = static_cast<std::uint32_t>(text.size());
	text.insert(text.end(), s, s + n);
	text.push_back('\0');
	return at;
}

int SoundPool::findName(const char *key) const
{
	int lo = 0, hi = static_cast<int>(names.size());
	while (lo < hi)
	{
		const int mid = (lo + hi) >> 1;
		const int c = std::strcmp(text.data() + names[mid].key, key);
		if (c == 0)
			return mid;
		if (c < 0)
			lo = mid + 1;
		else
			hi = mid;
	}
	return -lo - 1;
}

// shrink_to_fit() keeps the old buffer if the copy cannot be allocated.
void SoundPool::trim()
{
	trimmed = true;
	text.shrink_to_fit();
	dirs.shrink_to_fit();
	files.shrink_to_fit();
	names.shrink_to_fit();
}

// soundName stays empty: nothing on the DS reads it.
SoundPoolEntry *SoundPool::entryFor(std::size_t index)
{
	const PooledFile &f = files[index];
	scratch.soundUrl.assign(text.data() + dirs[f.dir]);
	scratch.soundUrl.append(text.data() + f.tail);
	return &scratch;
}
#endif

SoundPoolEntry *SoundPool::addSound(const jstring &s, const std::string &file)
{
#if !defined(DSI_PLATFORM)
    const jstring s1 = s;
#endif
    std::vector<char_t> name = String::toUtf16(s);

    // Java uses substring(0, s.indexOf(".")); a missing dot is an error, not a
    // request to keep the whole filename.
    auto dot = std::find(name.begin(), name.end(), static_cast<char_t>('.'));
    if (dot == name.end())
        throw std::out_of_range("SoundPool name has no extension separator");
    name.erase(dot, name.end());

    if (motionX)
    {
        // Character.isDigit(char) tests the Java UTF-16 unit, not an UTF-8 byte.
        while (!name.empty() && JavaUnicode::isDigit(name.back()))
            name.pop_back();
    }

    for (char_t &c : name)
        if (c == static_cast<char_t>('/')) c = static_cast<char_t>('.');
    const jstring key = String::fromUtf16(name);

#if defined(DSI_PLATFORM)
    if (files.size() >= kNoFile)
        return nullptr; // 65,535 files: far past any pak
    trimmed = false;
    int at = findName(key.c_str());
    if (at < 0)
    {
        at = -at - 1;
        PooledName n;
        n.key = addText(key.c_str(), key.size());
        n.first = n.last = kNoFile;
        n.count = 0;
        names.insert(names.begin() + at, n);
    }

    const std::size_t slash = file.rfind('/');
    const std::size_t dirLen = slash == std::string::npos ? 0 : slash + 1;
    std::size_t dir = dirs.size();
    // Registration walks the tree a directory at a time: newest first.
    for (std::size_t i = dirs.size(); i-- > 0;)
    {
        const char *d = text.data() + dirs[i];
        if (std::strlen(d) == dirLen && file.compare(0, dirLen, d) == 0)
        {
            dir = i;
            break;
        }
    }
    if (dir == dirs.size())
    {
        if (dirs.size() >= 0xFFFF)
            return nullptr;
        dirs.push_back(addText(file.data(), dirLen));
    }

    PooledFile f;
    f.tail = addText(file.data() + dirLen, file.size() - dirLen);
    f.dir = static_cast<std::uint16_t>(dir);
    f.next = kNoFile;
    const std::uint16_t index = static_cast<std::uint16_t>(files.size());
    files.push_back(f);
    PooledName &n = names[static_cast<std::size_t>(at)];
    if (n.count == 0)
        n.first = index;
    else
        files[n.last].next = index;
    n.last = index;
    ++n.count;
    numberOfSoundPoolEntries++;
    return entryFor(index);
#else
    auto it = nameToSoundPoolEntriesMapping.find(key);
    if (it == nameToSoundPoolEntriesMapping.end())
    {
        nameToSoundPoolEntriesMapping[key] = std::vector<SoundPoolEntry*>();
        it = nameToSoundPoolEntriesMapping.find(key);
    }

    SoundPoolEntry *entry = new SoundPoolEntry(s1, file);
    it->second.push_back(entry);
    allSoundPoolEntries.push_back(entry);
    numberOfSoundPoolEntries++;
    return entry;
#endif
}

SoundPoolEntry *SoundPool::getRandomSound()
{
#if defined(DSI_PLATFORM)
	if (!trimmed)
		trim();
	if (files.empty())
		return nullptr;

	int_t idx = rand.nextInt(files.size());
	return entryFor(static_cast<std::size_t>(idx));
#else
	if (allSoundPoolEntries.empty())
		return nullptr;

	int_t idx = rand.nextInt(allSoundPoolEntries.size());
	return allSoundPoolEntries[idx];
#endif
}

SoundPoolEntry *SoundPool::getRandomSoundFromSoundPool(const jstring &s)
{
#if defined(DSI_PLATFORM)
	if (!trimmed)
		trim();
	const int at = findName(s.c_str());
	if (at < 0)
		return nullptr;
	const PooledName &n = names[static_cast<std::size_t>(at)];
	if (n.count == 0)
		return nullptr;

	int_t idx = rand.nextInt(n.count);
	std::uint16_t f = n.first;
	while (idx-- > 0)
		f = files[f].next;
	return entryFor(f);
#else
	auto it = nameToSoundPoolEntriesMapping.find(s);
	if (it == nameToSoundPoolEntriesMapping.end())
		return nullptr;

	std::vector<SoundPoolEntry*> &entries = it->second;
	if (entries.empty())
		return nullptr;

	int_t idx = rand.nextInt(entries.size());
	return entries[idx];
#endif
}
