#pragma once

#include "java/Type.h"
#include "java/String.h"
#include "java/HashSet.h"
#include <functional>
#include <map>
#include <typeindex>
#include <vector>
#include "EntityEggInfo.h"

class World;
class Entity;
class NBTTagCompound;

struct EntityEggIdHash
{
    int_t operator()(int_t value) const { return value; }
};

struct EntityEggIdEqual
{
    bool operator()(int_t lhs, int_t rhs) const { return lhs == rhs; }
};

// net.minecraft.src.EntityList
class EntityList
{
public:
    static Entity *createEntityInWorld(jstring s, World *world);
    static Entity *createEntityByName(jstring s, World *world) { return createEntityInWorld(s, world); }
    static Entity *createEntityFromNBT(NBTTagCompound *nbttagcompound, World *world);
    static Entity *createEntity(int_t i, World *world);
    static Entity *createEntityByID(int_t i, World *world) { return createEntity(i, world); }
    static int_t getEntityID(Entity *entity);
    static jstring getEntityString(Entity *entity);
    static jstring getStringFromID(int_t id);
    static const EntityEggInfo *getEggInfo(int_t id);
    static std::vector<int_t> getEntityEggIDs();

    // Java addMapping(Class, String, int) -> C++ template; factory replaces reflection.
    // Each class brings only its factory, a plain function: the maps are filled by
    // addFactory(), once for all of them, and one std::function handler calls them
    // all (a class's own handler and map code were ~0.8 KB on the DSi).
    template<typename T>
    static void addMapping(jstring s, int_t i)
    {
        addFactory(s, i, [](World *w) -> Entity * { return new T(w); }, typeid(T));
    }

    template<typename T>
    static void addMapping(jstring s, int_t i, int_t primaryColor, int_t secondaryColor)
	{
		addMapping<T>(s, i);
		addEgg(i, primaryColor, secondaryColor);
	}

private:
    static void addFactory(const jstring &s, int_t i, Entity *(*factory)(World *), const std::type_info &type);
    static void addEgg(int_t i, int_t primaryColor, int_t secondaryColor);
    static std::map<int_t, EntityEggInfo> entityEggs;
    static JavaHashSet<int_t, EntityEggIdHash, EntityEggIdEqual> entityEggOrder;
    static std::map<jstring, std::function<Entity *(World *)>> stringToClassMapping;
    static std::map<std::type_index, jstring> classToStringMapping;
    static std::map<int_t, std::function<Entity *(World *)>> IDtoClassMapping;
    static std::map<std::type_index, int_t> classToIDMapping;
};
