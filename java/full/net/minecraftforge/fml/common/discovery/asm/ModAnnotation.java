/* Forge 1.12.2's ModAnnotation, which is pure data: an annotation's values as FML's ASMDataTable holds them, an enum
 * constant among them as an EnumHolder. ShimGen classes it with FML's discovery (the engine's), so without these
 * bodies EnumHolder was a stub whose getValue answered "" - and ConfigManager.loadData, which reads @Config's type
 * as one, failed every mod's configuration ("No enum constant ...Config.Type."). Written as Forge has it. */
package net.minecraftforge.fml.common.discovery.asm;

import java.util.ArrayList;
import java.util.HashMap;
import java.util.Map;

import org.objectweb.asm.Type;

public class ModAnnotation {
    public static class EnumHolder {
        private final String desc;
        private final String value;

        public EnumHolder(String desc, String value) {
            this.desc = desc;
            this.value = value;
        }

        public String getDesc() { return desc; }
        public String getValue() { return value; }
    }

    ASMModParser.AnnotationType type;
    Type asmType;
    String member;
    Map<String, Object> values = new HashMap<>();
    private ArrayList<Object> arrayList;
    private String arrayName;

    public ModAnnotation(ASMModParser.AnnotationType type, Type asmType, String member) {
        this.type = type;
        this.asmType = asmType;
        this.member = member;
    }

    public ModAnnotation(ASMModParser.AnnotationType type, Type asmType, ModAnnotation parent) {
        this.type = type;
        this.asmType = asmType;
    }

    @Override
    public String toString() {
        return "Annotation{type=" + type + ", name=" + (asmType == null ? null : asmType.getClassName()) + ", member=" + member
               + ", values=" + values + "}";
    }

    public ASMModParser.AnnotationType getType() { return type; }
    public Type getASMType() { return asmType; }
    public String getMember() { return member; }
    public Map<String, Object> getValues() { return values; }

    public void addArray(String name) {
        this.arrayList = new ArrayList<>();
        this.arrayName = name;
    }

    public void addProperty(String key, Object value) {
        if (this.arrayList != null) arrayList.add(value);
        else values.put(key, value);
    }

    public void addEnumProperty(String key, String enumName, String value) {
        addProperty(key, new EnumHolder(enumName, value));
    }

    public void endArray() {
        values.put(arrayName, arrayList);
        arrayList = null;
    }

    public ModAnnotation addChildAnnotation(String name, String desc) {
        ModAnnotation child = new ModAnnotation(ASMModParser.AnnotationType.SUBTYPE, Type.getType(desc), this);
        addProperty(name, child.getValues());
        return child;
    }
}
