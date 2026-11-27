package net.kdt.patchjna;

import java.io.*;
import java.lang.instrument.ClassFileTransformer;
import java.lang.instrument.IllegalClassFormatException;
import java.lang.instrument.Instrumentation;
import com.metallum.asm.ClassReader;
import com.metallum.asm.ClassWriter;
import com.metallum.asm.Opcodes;
import com.metallum.asm.tree.ClassNode;
import com.metallum.asm.tree.InsnNode;
import com.metallum.asm.tree.MethodNode;
import java.security.ProtectionDomain;

public class PatchJNAAgent implements ClassFileTransformer {
    public byte[] transform(ClassLoader loader, String className, Class<?> classBeingRedefined,
    ProtectionDomain protectionDomain, byte[] classfileBuffer) throws IllegalClassFormatException {
        byte[] transformeredByteCode = classfileBuffer;
        if ("com/mojang/blaze3d/platform/MacosUtil".equals(className)) {
            return patchMacMenu(classfileBuffer);
        }
        if ("com/sun/jna/Platform".equals(className)) {
            System.out.println("PatchJNAAgent: Replacing class");
            try {
                InputStream inputStream = PatchJNAAgent.class.getClassLoader().getResourceAsStream("com/sun/jna/Platform.class.patch");
                transformeredByteCode = new byte[inputStream.available()];
                DataInputStream dataInputStream = new DataInputStream(inputStream);
                dataInputStream.readFully(transformeredByteCode);
            } catch (Exception e) {
                e.printStackTrace();
            }
        }
        return transformeredByteCode;
    }

    private static byte[] patchMacMenu(byte[] bytes) {
        ClassReader reader = new ClassReader(bytes);
        ClassNode type = new ClassNode();
        reader.accept(type, 0);
        boolean changed = false;
        for (MethodNode method : type.methods) {
            boolean menuAction = "disableCloseWindowMenuItem".equals(method.name)
                    && "()V".equals(method.desc);
            boolean sdlHint = ("setCtrlClickEmulatesRightClick".equals(method.name)
                    || "setFullscreenMenuVisibility".equals(method.name))
                    && "(Z)V".equals(method.desc);
            if (!(menuAction || sdlHint) || (method.access & Opcodes.ACC_STATIC) == 0
                    || (method.access & (Opcodes.ACC_NATIVE | Opcodes.ACC_ABSTRACT)) != 0) {
                continue;
            }
            method.instructions.clear();
            method.tryCatchBlocks.clear();
            method.localVariables = null;
            method.visibleLocalVariableAnnotations = null;
            method.invisibleLocalVariableAnnotations = null;
            method.instructions.add(new InsnNode(Opcodes.RETURN));
            method.maxStack = 0;
            changed = true;
        }
        if (!changed) {
            return null;
        }
        ClassWriter writer = new ClassWriter(reader, 0);
        type.accept(writer);
        System.out.println("PatchJNAAgent: disabled macOS window menu actions");
        return writer.toByteArray();
    }

    public static void premain(String args, Instrumentation instrumentation) {
        System.out.println("PatchJNAAgent: premain called");
        instrumentation.addTransformer(new PatchJNAAgent());
    }
}
