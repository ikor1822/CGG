#include "application.hpp"

#include <imgui.h>
#include <vulkan/vulkan.h>
#include <vk_mem_alloc.h>
#define STB_IMAGE_IMPLEMENTATION
#include <stb_image.h>

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iostream>
#include <iterator>
#include <vector>

namespace application {
namespace {
constexpr uint32_t SEGMENTS = 64;
constexpr const char* TEXTURE_PATH = "assets/cone_texture.png";

VkShaderModule vertex_shader = VK_NULL_HANDLE, fragment_shader = VK_NULL_HANDLE;
VkPipelineLayout pipeline_layout = VK_NULL_HANDLE;
VkPipeline graphics_pipeline = VK_NULL_HANDLE;
VkPipeline shadow_pipeline = VK_NULL_HANDLE;
VkDescriptorSetLayout descriptor_set_layout = VK_NULL_HANDLE;
VkDescriptorPool descriptor_pool = VK_NULL_HANDLE;
VkDescriptorSet descriptor_set = VK_NULL_HANDLE;

VkBuffer vertex_buffer = VK_NULL_HANDLE, index_buffer = VK_NULL_HANDLE;
VmaAllocation vertex_allocation = VK_NULL_HANDLE, index_allocation = VK_NULL_HANDLE;
VkBuffer uniform_buffer = VK_NULL_HANDLE;
VmaAllocation uniform_allocation = VK_NULL_HANDLE;
void* uniform_mapped = nullptr;
VkDeviceSize uniform_stride = 0;

VkImage texture_image = VK_NULL_HANDLE;
VmaAllocation texture_allocation = VK_NULL_HANDLE;
VkImageView texture_view = VK_NULL_HANDLE;
VkSampler texture_sampler = VK_NULL_HANDLE;

constexpr uint32_t SHADOW_MAP_SIZE = 2048;
VkImage shadow_image = VK_NULL_HANDLE;
VmaAllocation shadow_allocation = VK_NULL_HANDLE;
VkImageView shadow_view = VK_NULL_HANDLE;
VkSampler shadow_sampler = VK_NULL_HANDLE;
VkFormat shadow_format = VK_FORMAT_D32_SFLOAT;
bool shadow_initialized = false;
uint32_t index_count = 0;

float rotation_y = 0.55f;
float camera_x = 0.0f, camera_y = 0.0f, camera_z = 3.0f;
float camera_yaw = 0.0f, camera_pitch = 0.0f, fov = 1.0f;
float light_x = -0.5f, light_y = -1.0f, light_z = -0.7f;
float light_r = 1.0f, light_g = 1.0f, light_b = 1.0f;
float light_intensity = 0.9f, ambient = 0.22f;
float spec_r = 1.0f, spec_g = 1.0f, spec_b = 1.0f, shininess = 32.0f;
float shadow_area = 5.0f;
float depth_bias = 1.25f;

struct Vertex { float position[3]; float normal[3]; float uv[2]; };
struct alignas(16) SceneUniform {
    float camera[4];       // xyz, yaw
    float camera_projection[4]; // pitch, fov, aspect, unused
    float light_direction[4];   // xyz, intensity
    float light_color[4];       // rgb, ambient
    float specular_shininess[4];// rgb, shininess
    float rotation[4];          // y rotation, unused...
    float light_view_projection[16]; // column-major light matrix
};

static_assert(sizeof(SceneUniform) == 160);

void normalize3(float v[3]) {
    const float len = std::sqrt(v[0]*v[0] + v[1]*v[1] + v[2]*v[2]);
    if (len > 1e-6f) { v[0] /= len; v[1] /= len; v[2] /= len; }
    else { v[0] = 0.0f; v[1] = -1.0f; v[2] = 0.0f; }
}
void cross3(const float a[3], const float b[3], float out[3]) {
    out[0] = a[1]*b[2] - a[2]*b[1];
    out[1] = a[2]*b[0] - a[0]*b[2];
    out[2] = a[0]*b[1] - a[1]*b[0];
}
float dot3(const float a[3], const float b[3]) { return a[0]*b[0] + a[1]*b[1] + a[2]*b[2]; }
void makeLightViewProjection(float out[16]) {
    const float center[3] = {0.0f, -0.1f, 0.0f};
    float direction[3] = {light_x, light_y, light_z};
    normalize3(direction);
    // light_x/y/z describe the direction from the shaded point toward the sun.
    float eye[3] = {center[0] - direction[0]*12.0f,
                    center[1] - direction[1]*12.0f,
                    center[2] - direction[2]*12.0f};
    float forward[3] = {center[0]-eye[0], center[1]-eye[1], center[2]-eye[2]};
    normalize3(forward);
    const float world_up[3] = {0.0f, 1.0f, 0.0f};
    const float world_side[3] = {0.0f, 0.0f, 1.0f};
    float right[3];
    if (std::fabs(dot3(forward, world_up)) > 0.98f)
        cross3(forward, world_side, right);
    else
        cross3(forward, world_up, right);
    normalize3(right);
    float up[3]; cross3(right, forward, up); normalize3(up);

    float view[16] = {};
    view[0]=right[0]; view[4]=right[1]; view[8]=right[2]; view[12]=-dot3(right,eye);
    view[1]=up[0]; view[5]=up[1]; view[9]=up[2]; view[13]=-dot3(up,eye);
    view[2]=-forward[0]; view[6]=-forward[1]; view[10]=-forward[2]; view[14]=dot3(forward,eye);
    view[15]=1.0f;

    const float near_plane=0.1f, far_plane=30.0f;
    const float f=shadow_area;
    float projection[16] = {};
    projection[0]=2.0f/f;
    projection[5]=-2.0f/f;
    projection[10]=1.0f/(near_plane-far_plane);
    projection[14]=near_plane/(near_plane-far_plane);
    projection[15]=1.0f;

    // Column-major multiplication: out = projection * view.
    for (int col=0; col<4; ++col) {
        for (int row=0; row<4; ++row) {
            out[col*4+row]=0.0f;
            for (int k=0; k<4; ++k)
                out[col*4+row] += projection[k*4+row] * view[col*4+k];
        }
    }
}


std::vector<char> readFile(const char* path) {
    std::ifstream file(path, std::ios::ate | std::ios::binary);
    if (!file) { std::cerr << "Cannot open " << path << '\n'; return {}; }
    const size_t size = static_cast<size_t>(file.tellg());
    std::vector<char> data(size);
    file.seekg(0); file.read(data.data(), static_cast<std::streamsize>(size));
    return data;
}
bool makeShader(const std::vector<char>& code, VkShaderModule& module) {
    if (code.empty()) return false;
    VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    ci.codeSize = code.size(); ci.pCode = reinterpret_cast<const uint32_t*>(code.data());
    return vkCreateShaderModule(graphics::internal::context.device, &ci, nullptr, &module) == VK_SUCCESS;
}
bool createBuffer(VkDeviceSize size, VkBufferUsageFlags usage, VmaMemoryUsage memory_usage,
                  VkBuffer& buffer, VmaAllocation& allocation, VmaAllocationCreateFlags flags = 0) {
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size = size; bi.usage = usage; bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    VmaAllocationCreateInfo ai{}; ai.usage = memory_usage; ai.flags = flags;
    return vmaCreateBuffer(graphics::internal::context.allocator, &bi, &ai, &buffer, &allocation, nullptr) == VK_SUCCESS;
}
VkCommandPool one_time_pool = VK_NULL_HANDLE;
VkCommandBuffer beginOneTime() {
    auto& c = graphics::internal::context;
    VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    // A transient pool is created locally so application code does not depend on starter internals.
    VkCommandPool pool = VK_NULL_HANDLE;
    VkCommandPoolCreateInfo pi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pi.queueFamilyIndex = c.graphics_queue_index;
    pi.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
    if (vkCreateCommandPool(c.device, &pi, nullptr, &pool) != VK_SUCCESS) return VK_NULL_HANDLE;
    one_time_pool = pool;
    ai.commandPool = pool; ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY; ai.commandBufferCount = 1;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    if (vkAllocateCommandBuffers(c.device, &ai, &cmd) != VK_SUCCESS) { vkDestroyCommandPool(c.device,pool,nullptr); one_time_pool=VK_NULL_HANDLE; return VK_NULL_HANDLE; }
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (vkBeginCommandBuffer(cmd, &begin) != VK_SUCCESS) { vkDestroyCommandPool(c.device,pool,nullptr); one_time_pool=VK_NULL_HANDLE; return VK_NULL_HANDLE; }
    return cmd;
}
void endOneTime(VkCommandBuffer cmd) {
    auto& c = graphics::internal::context;
    if (!cmd) return;
    vkEndCommandBuffer(cmd);
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO}; si.commandBufferCount = 1; si.pCommandBuffers = &cmd;
    vkQueueSubmit(c.graphics_queue, 1, &si, VK_NULL_HANDLE);
    vkQueueWaitIdle(c.graphics_queue);
    // Command buffer's pool is obtained from the command buffer allocation's known local lifetime.
    // The pool is recovered through a small registry below.
    vkFreeCommandBuffers(c.device, one_time_pool, 1, &cmd);
    vkDestroyCommandPool(c.device, one_time_pool, nullptr);
    one_time_pool = VK_NULL_HANDLE;
}
bool uploadBuffer(const void* data, VkDeviceSize size, VkBufferUsageFlags usage,
                  VkBuffer& dst, VmaAllocation& dst_alloc) {
    VkBuffer staging{}; VmaAllocation staging_alloc{};
    if (!createBuffer(size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, VMA_MEMORY_USAGE_CPU_ONLY, staging, staging_alloc, VMA_ALLOCATION_CREATE_MAPPED_BIT)) return false;
    VmaAllocationInfo info{}; vmaGetAllocationInfo(graphics::internal::context.allocator, staging_alloc, &info);
    std::memcpy(info.pMappedData, data, static_cast<size_t>(size));
    if (!createBuffer(size, usage | VK_BUFFER_USAGE_TRANSFER_DST_BIT, VMA_MEMORY_USAGE_GPU_ONLY, dst, dst_alloc)) {
        vmaDestroyBuffer(graphics::internal::context.allocator, staging, staging_alloc); return false;
    }
    VkCommandBuffer cmd = beginOneTime();
    if (!cmd) { vmaDestroyBuffer(graphics::internal::context.allocator, staging, staging_alloc); return false; }
    VkBufferCopy copy{0,0,size}; vkCmdCopyBuffer(cmd, staging, dst, 1, &copy);
    endOneTime(cmd);
    vmaDestroyBuffer(graphics::internal::context.allocator, staging, staging_alloc);
    return true;
}
void makeCone(std::vector<Vertex>& vertices, std::vector<uint32_t>& indices) {
    constexpr float pi = 3.14159265358979323846f;
    const float radius=0.7f, bottom=-0.7f, apex=0.7f, height=apex-bottom;
    auto add = [&](float x,float y,float z,float nx,float ny,float nz,float u,float v) {
        vertices.push_back({{x,y,z},{nx,ny,nz},{u,v}});
        indices.push_back(static_cast<uint32_t>(indices.size()));
    };
    for (uint32_t i=0;i<SEGMENTS;++i) {
        float a0=2*pi*i/SEGMENTS, a1=2*pi*(i+1)/SEGMENTS;
        float am=(a0+a1)*0.5f;
        float x0=radius*std::cos(a0), z0=radius*std::sin(a0);
        float x1=radius*std::cos(a1), z1=radius*std::sin(a1);
        float u0=float(i)/SEGMENTS, u1=float(i+1)/SEGMENTS;
        // side triangle: apex, rim point 0, rim point 1
        add(0,apex,0,std::cos(am),radius/height,std::sin(am),(u0+u1)*0.5f,0);
        add(x0,bottom,z0,std::cos(a0),radius/height,std::sin(a0),u0,1);
        add(x1,bottom,z1,std::cos(a1),radius/height,std::sin(a1),u1,1);
        // bottom cap
        add(0,bottom,0,0,-1,0,0.5f,0.5f);
        add(x1,bottom,z1,0,-1,0,0.5f+0.5f*std::cos(a1),0.5f+0.5f*std::sin(a1));
        add(x0,bottom,z0,0,-1,0,0.5f+0.5f*std::cos(a0),0.5f+0.5f*std::sin(a0));
    }
}
bool createGeometry() {
    std::vector<Vertex> vertices; std::vector<uint32_t> indices;
    vertices.reserve(SEGMENTS*6); indices.reserve(SEGMENTS*6);
    makeCone(vertices,indices);
    // Large horizontal floor plane. It receives the cone's shadow.
    const uint32_t base = static_cast<uint32_t>(vertices.size());
    vertices.push_back({{-5.0f,-0.72f,-5.0f},{0.0f,1.0f,0.0f},{0.0f,0.0f}});
    vertices.push_back({{ 5.0f,-0.72f,-5.0f},{0.0f,1.0f,0.0f},{5.0f,0.0f}});
    vertices.push_back({{ 5.0f,-0.72f, 5.0f},{0.0f,1.0f,0.0f},{5.0f,5.0f}});
    vertices.push_back({{-5.0f,-0.72f, 5.0f},{0.0f,1.0f,0.0f},{0.0f,5.0f}});
    const uint32_t floor_indices[] = {base,base+2,base+1, base,base+3,base+2};
    indices.insert(indices.end(), std::begin(floor_indices), std::end(floor_indices));
    index_count = static_cast<uint32_t>(indices.size());
    return uploadBuffer(vertices.data(),vertices.size()*sizeof(Vertex),VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,vertex_buffer,vertex_allocation)
        && uploadBuffer(indices.data(),indices.size()*sizeof(uint32_t),VK_BUFFER_USAGE_INDEX_BUFFER_BIT,index_buffer,index_allocation);
}
bool createTexture() {
    int width=0,height=0,channels=0;
    stbi_uc* pixels=stbi_load(TEXTURE_PATH,&width,&height,&channels,STBI_rgb_alpha);
    if (!pixels) { std::cerr << "Texture load failed: " << TEXTURE_PATH << " : " << stbi_failure_reason() << '\n'; return false; }
    VkDeviceSize size=static_cast<VkDeviceSize>(width)*height*4;
    VkBuffer staging{}; VmaAllocation staging_alloc{};
    if (!createBuffer(size,VK_BUFFER_USAGE_TRANSFER_SRC_BIT,VMA_MEMORY_USAGE_CPU_ONLY,staging,staging_alloc,VMA_ALLOCATION_CREATE_MAPPED_BIT)) { stbi_image_free(pixels); return false; }
    VmaAllocationInfo info{}; vmaGetAllocationInfo(graphics::internal::context.allocator,staging_alloc,&info);
    std::memcpy(info.pMappedData,pixels,static_cast<size_t>(size)); stbi_image_free(pixels);
    VkImageCreateInfo image{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    image.imageType=VK_IMAGE_TYPE_2D; image.format=VK_FORMAT_R8G8B8A8_SRGB;
    image.extent={static_cast<uint32_t>(width),static_cast<uint32_t>(height),1};
    image.mipLevels=1; image.arrayLayers=1; image.samples=VK_SAMPLE_COUNT_1_BIT;
    image.tiling=VK_IMAGE_TILING_OPTIMAL; image.usage=VK_IMAGE_USAGE_TRANSFER_DST_BIT|VK_IMAGE_USAGE_SAMPLED_BIT;
    image.sharingMode=VK_SHARING_MODE_EXCLUSIVE; image.initialLayout=VK_IMAGE_LAYOUT_UNDEFINED;
    VmaAllocationCreateInfo alloc{}; alloc.usage=VMA_MEMORY_USAGE_GPU_ONLY;
    if (vmaCreateImage(graphics::internal::context.allocator,&image,&alloc,&texture_image,&texture_allocation,nullptr)!=VK_SUCCESS) {
        vmaDestroyBuffer(graphics::internal::context.allocator,staging,staging_alloc); return false;
    }
    VkCommandBuffer cmd=beginOneTime(); if (!cmd) { vmaDestroyBuffer(graphics::internal::context.allocator,staging,staging_alloc); return false; }
    VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    barrier.oldLayout=VK_IMAGE_LAYOUT_UNDEFINED; barrier.newLayout=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    barrier.srcQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED; barrier.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
    barrier.image=texture_image; barrier.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
    barrier.dstAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;
    vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,0,0,nullptr,0,nullptr,1,&barrier);
    VkBufferImageCopy region{}; region.imageSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,0,1};
    region.imageExtent={static_cast<uint32_t>(width),static_cast<uint32_t>(height),1};
    vkCmdCopyBufferToImage(cmd,staging,texture_image,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,1,&region);
    barrier.oldLayout=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL; barrier.newLayout=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    barrier.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT; barrier.dstAccessMask=VK_ACCESS_SHADER_READ_BIT;
    vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,0,0,nullptr,0,nullptr,1,&barrier);
    endOneTime(cmd); vmaDestroyBuffer(graphics::internal::context.allocator,staging,staging_alloc);
    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.image=texture_image; vi.viewType=VK_IMAGE_VIEW_TYPE_2D; vi.format=VK_FORMAT_R8G8B8A8_SRGB;
    vi.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
    if (vkCreateImageView(graphics::internal::context.device,&vi,nullptr,&texture_view)!=VK_SUCCESS) return false;
    VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    si.magFilter=VK_FILTER_LINEAR; si.minFilter=VK_FILTER_LINEAR;
    si.addressModeU=si.addressModeV=si.addressModeW=VK_SAMPLER_ADDRESS_MODE_REPEAT;
    si.anisotropyEnable=VK_FALSE; si.maxAnisotropy=1.0f; si.borderColor=VK_BORDER_COLOR_INT_OPAQUE_BLACK;
    si.unnormalizedCoordinates=VK_FALSE; si.compareEnable=VK_FALSE; si.mipmapMode=VK_SAMPLER_MIPMAP_MODE_LINEAR;
    return vkCreateSampler(graphics::internal::context.device,&si,nullptr,&texture_sampler)==VK_SUCCESS;
}
bool createShadowResources() {
    auto& c = graphics::internal::context;
    VkFormatProperties format_properties{};
    vkGetPhysicalDeviceFormatProperties(c.physical_device, shadow_format, &format_properties);
    const VkFormatFeatureFlags required = VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
    if ((format_properties.optimalTilingFeatures & required) != required) {
        std::cerr << "D32_SFLOAT does not support sampled depth attachment on this GPU\n";
        return false;
    }

    VkImageCreateInfo image{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    image.imageType=VK_IMAGE_TYPE_2D; image.format=shadow_format;
    image.extent={SHADOW_MAP_SIZE,SHADOW_MAP_SIZE,1};
    image.mipLevels=1; image.arrayLayers=1; image.samples=VK_SAMPLE_COUNT_1_BIT;
    image.tiling=VK_IMAGE_TILING_OPTIMAL;
    image.usage=VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT|VK_IMAGE_USAGE_SAMPLED_BIT;
    image.sharingMode=VK_SHARING_MODE_EXCLUSIVE; image.initialLayout=VK_IMAGE_LAYOUT_UNDEFINED;
    VmaAllocationCreateInfo allocation{}; allocation.usage=VMA_MEMORY_USAGE_GPU_ONLY;
    if (vmaCreateImage(c.allocator,&image,&allocation,&shadow_image,&shadow_allocation,nullptr)!=VK_SUCCESS) return false;

    VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    view.image=shadow_image; view.viewType=VK_IMAGE_VIEW_TYPE_2D; view.format=shadow_format;
    view.subresourceRange={VK_IMAGE_ASPECT_DEPTH_BIT,0,1,0,1};
    if (vkCreateImageView(c.device,&view,nullptr,&shadow_view)!=VK_SUCCESS) return false;

    VkSamplerCreateInfo sampler{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    sampler.magFilter=VK_FILTER_NEAREST; sampler.minFilter=VK_FILTER_NEAREST;
    sampler.mipmapMode=VK_SAMPLER_MIPMAP_MODE_NEAREST;
    sampler.addressModeU=VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
    sampler.addressModeV=VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
    sampler.addressModeW=VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
    sampler.borderColor=VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE;
    sampler.compareEnable=VK_TRUE; sampler.compareOp=VK_COMPARE_OP_LESS;
    sampler.minLod=0.0f; sampler.maxLod=0.0f;
    return vkCreateSampler(c.device,&sampler,nullptr,&shadow_sampler)==VK_SUCCESS;
}

bool createUniformAndDescriptors() {
    auto& c=graphics::internal::context;
    VkPhysicalDeviceProperties props{}; vkGetPhysicalDeviceProperties(c.physical_device,&props);
    uniform_stride=(sizeof(SceneUniform)+props.limits.minUniformBufferOffsetAlignment-1)&~(props.limits.minUniformBufferOffsetAlignment-1);
    if (!createBuffer(uniform_stride,VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,VMA_MEMORY_USAGE_CPU_TO_GPU,uniform_buffer,uniform_allocation,VMA_ALLOCATION_CREATE_MAPPED_BIT)) return false;
    VmaAllocationInfo ai{}; vmaGetAllocationInfo(c.allocator,uniform_allocation,&ai); uniform_mapped=ai.pMappedData;

    VkDescriptorSetLayoutBinding bindings[3]{};
    bindings[0].binding=0; bindings[0].descriptorType=VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC; bindings[0].descriptorCount=1; bindings[0].stageFlags=VK_SHADER_STAGE_VERTEX_BIT|VK_SHADER_STAGE_FRAGMENT_BIT;
    bindings[1].binding=1; bindings[1].descriptorType=VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; bindings[1].descriptorCount=1; bindings[1].stageFlags=VK_SHADER_STAGE_FRAGMENT_BIT;
    bindings[2].binding=2; bindings[2].descriptorType=VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; bindings[2].descriptorCount=1; bindings[2].stageFlags=VK_SHADER_STAGE_FRAGMENT_BIT;
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO}; li.bindingCount=3; li.pBindings=bindings;
    if(vkCreateDescriptorSetLayout(c.device,&li,nullptr,&descriptor_set_layout)!=VK_SUCCESS) return false;
    VkDescriptorPoolSize sizes[2]={{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC,1},{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,2}};
    VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO}; pi.maxSets=1; pi.poolSizeCount=2; pi.pPoolSizes=sizes;
    if(vkCreateDescriptorPool(c.device,&pi,nullptr,&descriptor_pool)!=VK_SUCCESS) return false;
    VkDescriptorSetAllocateInfo dai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO}; dai.descriptorPool=descriptor_pool; dai.descriptorSetCount=1; dai.pSetLayouts=&descriptor_set_layout;
    if(vkAllocateDescriptorSets(c.device,&dai,&descriptor_set)!=VK_SUCCESS) return false;
    VkDescriptorBufferInfo dbi{uniform_buffer,0,sizeof(SceneUniform)};
    VkDescriptorImageInfo albedo{texture_sampler,texture_view,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkDescriptorImageInfo shadow{shadow_sampler,shadow_view,VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet writes[3]{};
    writes[0]={VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}; writes[0].dstSet=descriptor_set; writes[0].dstBinding=0; writes[0].descriptorCount=1; writes[0].descriptorType=VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC; writes[0].pBufferInfo=&dbi;
    writes[1]={VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}; writes[1].dstSet=descriptor_set; writes[1].dstBinding=1; writes[1].descriptorCount=1; writes[1].descriptorType=VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; writes[1].pImageInfo=&albedo;
    writes[2]={VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}; writes[2].dstSet=descriptor_set; writes[2].dstBinding=2; writes[2].descriptorCount=1; writes[2].descriptorType=VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; writes[2].pImageInfo=&shadow;
    vkUpdateDescriptorSets(c.device,3,writes,0,nullptr);
    return true;
}
bool createPipeline() {
    auto& c=graphics::internal::context;
    if(!makeShader(readFile("shaders/cone.vert.spv"),vertex_shader)||!makeShader(readFile("shaders/cone.frag.spv"),fragment_shader)) return false;
    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0]={VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO}; stages[0].stage=VK_SHADER_STAGE_VERTEX_BIT; stages[0].module=vertex_shader; stages[0].pName="main";
    stages[1]={VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO}; stages[1].stage=VK_SHADER_STAGE_FRAGMENT_BIT; stages[1].module=fragment_shader; stages[1].pName="main";
    VkVertexInputBindingDescription binding{0,sizeof(Vertex),VK_VERTEX_INPUT_RATE_VERTEX};
    VkVertexInputAttributeDescription attrs[3]={{0,0,VK_FORMAT_R32G32B32_SFLOAT,offsetof(Vertex,position)},{1,0,VK_FORMAT_R32G32B32_SFLOAT,offsetof(Vertex,normal)},{2,0,VK_FORMAT_R32G32_SFLOAT,offsetof(Vertex,uv)}};
    VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO}; vi.vertexBindingDescriptionCount=1; vi.pVertexBindingDescriptions=&binding; vi.vertexAttributeDescriptionCount=3; vi.pVertexAttributeDescriptions=attrs;
    VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO}; ia.topology=VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo vs{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO}; vs.viewportCount=1; vs.scissorCount=1;
    VkDynamicState dyns[]={VK_DYNAMIC_STATE_VIEWPORT,VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO}; ds.dynamicStateCount=2; ds.pDynamicStates=dyns;
    VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO}; rs.polygonMode=VK_POLYGON_MODE_FILL; rs.cullMode=VK_CULL_MODE_NONE; rs.frontFace=VK_FRONT_FACE_COUNTER_CLOCKWISE; rs.lineWidth=1.0f;
    VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO}; ms.rasterizationSamples=VK_SAMPLE_COUNT_1_BIT;
    VkPipelineDepthStencilStateCreateInfo dss{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO}; dss.depthTestEnable=VK_TRUE; dss.depthWriteEnable=VK_TRUE; dss.depthCompareOp=VK_COMPARE_OP_LESS;
    VkPipelineColorBlendAttachmentState ba{}; ba.colorWriteMask=VK_COLOR_COMPONENT_R_BIT|VK_COLOR_COMPONENT_G_BIT|VK_COLOR_COMPONENT_B_BIT|VK_COLOR_COMPONENT_A_BIT;
    VkPipelineColorBlendStateCreateInfo bs{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO}; bs.attachmentCount=1; bs.pAttachments=&ba;
    VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO}; pli.setLayoutCount=1; pli.pSetLayouts=&descriptor_set_layout;
    if(vkCreatePipelineLayout(c.device,&pli,nullptr,&pipeline_layout)!=VK_SUCCESS) return false;
    VkGraphicsPipelineCreateInfo gp{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO}; gp.stageCount=2; gp.pStages=stages; gp.pVertexInputState=&vi; gp.pInputAssemblyState=&ia; gp.pViewportState=&vs; gp.pRasterizationState=&rs; gp.pMultisampleState=&ms; gp.pDepthStencilState=&dss; gp.pColorBlendState=&bs; gp.pDynamicState=&ds; gp.layout=pipeline_layout; gp.renderPass=c.render_pass; gp.subpass=0;
    if(vkCreateGraphicsPipelines(c.device,VK_NULL_HANDLE,1,&gp,nullptr,&graphics_pipeline)!=VK_SUCCESS) return false;

    // Depth-only shadow pipeline using Vulkan 1.3 dynamic rendering.
    VkShaderModule shadow_vs=VK_NULL_HANDLE;
    if(!makeShader(readFile("shaders/shadow.vert.spv"),shadow_vs)) return false;
    VkPipelineShaderStageCreateInfo shadow_stage{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
    shadow_stage.stage=VK_SHADER_STAGE_VERTEX_BIT; shadow_stage.module=shadow_vs; shadow_stage.pName="main";
    VkVertexInputAttributeDescription shadow_attr{0,0,VK_FORMAT_R32G32B32_SFLOAT,offsetof(Vertex,position)};
    VkPipelineVertexInputStateCreateInfo shadow_vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    shadow_vi.vertexBindingDescriptionCount=1; shadow_vi.pVertexBindingDescriptions=&binding;
    shadow_vi.vertexAttributeDescriptionCount=1; shadow_vi.pVertexAttributeDescriptions=&shadow_attr;
    VkDynamicState shadow_dyns[]={VK_DYNAMIC_STATE_VIEWPORT,VK_DYNAMIC_STATE_SCISSOR,VK_DYNAMIC_STATE_DEPTH_BIAS};
    VkPipelineDynamicStateCreateInfo shadow_ds{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO}; shadow_ds.dynamicStateCount=3; shadow_ds.pDynamicStates=shadow_dyns;
    VkPipelineRasterizationStateCreateInfo shadow_rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    shadow_rs.polygonMode=VK_POLYGON_MODE_FILL; shadow_rs.cullMode=VK_CULL_MODE_NONE; shadow_rs.frontFace=VK_FRONT_FACE_COUNTER_CLOCKWISE; shadow_rs.lineWidth=1.0f; shadow_rs.depthBiasEnable=VK_TRUE;
    VkPipelineDepthStencilStateCreateInfo shadow_dss{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    shadow_dss.depthTestEnable=VK_TRUE; shadow_dss.depthWriteEnable=VK_TRUE; shadow_dss.depthCompareOp=VK_COMPARE_OP_LESS;
    VkPipelineColorBlendStateCreateInfo shadow_bs{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    VkPipelineRenderingCreateInfo rendering{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    rendering.depthAttachmentFormat=shadow_format;
    VkGraphicsPipelineCreateInfo shadow_gp{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    shadow_gp.pNext=&rendering; shadow_gp.stageCount=1; shadow_gp.pStages=&shadow_stage;
    shadow_gp.pVertexInputState=&shadow_vi; shadow_gp.pInputAssemblyState=&ia; shadow_gp.pViewportState=&vs;
    shadow_gp.pRasterizationState=&shadow_rs; shadow_gp.pMultisampleState=&ms; shadow_gp.pDepthStencilState=&shadow_dss;
    shadow_gp.pColorBlendState=&shadow_bs; shadow_gp.pDynamicState=&shadow_ds;
    shadow_gp.layout=pipeline_layout; shadow_gp.renderPass=VK_NULL_HANDLE;
    const VkResult result=vkCreateGraphicsPipelines(c.device,VK_NULL_HANDLE,1,&shadow_gp,nullptr,&shadow_pipeline);
    vkDestroyShaderModule(c.device,shadow_vs,nullptr);
    return result==VK_SUCCESS;
}
void destroyResources() {
    auto& c=graphics::internal::context; if(!c.device) return;
    if(graphics_pipeline) vkDestroyPipeline(c.device,graphics_pipeline,nullptr);
    if(shadow_pipeline) vkDestroyPipeline(c.device,shadow_pipeline,nullptr);
    if(pipeline_layout) vkDestroyPipelineLayout(c.device,pipeline_layout,nullptr);
    if(vertex_shader) vkDestroyShaderModule(c.device,vertex_shader,nullptr);
    if(fragment_shader) vkDestroyShaderModule(c.device,fragment_shader,nullptr);
    if(descriptor_pool) vkDestroyDescriptorPool(c.device,descriptor_pool,nullptr);
    if(descriptor_set_layout) vkDestroyDescriptorSetLayout(c.device,descriptor_set_layout,nullptr);
    if(shadow_sampler) vkDestroySampler(c.device,shadow_sampler,nullptr);
    if(shadow_view) vkDestroyImageView(c.device,shadow_view,nullptr);
    if(shadow_image) vmaDestroyImage(c.allocator,shadow_image,shadow_allocation);
    if(texture_sampler) vkDestroySampler(c.device,texture_sampler,nullptr);
    if(texture_view) vkDestroyImageView(c.device,texture_view,nullptr);
    if(texture_image) vmaDestroyImage(c.allocator,texture_image,texture_allocation);
    if(vertex_buffer) vmaDestroyBuffer(c.allocator,vertex_buffer,vertex_allocation);
    if(index_buffer) vmaDestroyBuffer(c.allocator,index_buffer,index_allocation);
    if(uniform_buffer) vmaDestroyBuffer(c.allocator,uniform_buffer,uniform_allocation);
    vertex_buffer=index_buffer=uniform_buffer=VK_NULL_HANDLE;
    texture_image=VK_NULL_HANDLE; texture_view=VK_NULL_HANDLE; texture_sampler=VK_NULL_HANDLE;
    graphics_pipeline = VK_NULL_HANDLE;
    shadow_pipeline = VK_NULL_HANDLE;
    shadow_image = VK_NULL_HANDLE; shadow_view = VK_NULL_HANDLE; shadow_sampler = VK_NULL_HANDLE; shadow_initialized = false;
    pipeline_layout = VK_NULL_HANDLE;
    vertex_shader = VK_NULL_HANDLE;
    fragment_shader = VK_NULL_HANDLE;
    descriptor_pool=VK_NULL_HANDLE; descriptor_set_layout=VK_NULL_HANDLE; uniform_mapped=nullptr;
}
}

bool initialize() {
    if(!createGeometry()) { std::cerr<<"Geometry creation failed\n"; return false; }
    if(!createTexture()) { std::cerr<<"Texture creation failed\n"; return false; }
    if(!createShadowResources()) { std::cerr<<"Shadow resources creation failed\n"; return false; }
    if(!createUniformAndDescriptors()) { std::cerr<<"Uniform/descriptors creation failed\n"; return false; }
    if(!createPipeline()) { std::cerr<<"Pipeline creation failed\n"; return false; }
    return true;
}
void shutdown() {
    vkDeviceWaitIdle(graphics::internal::context.device);
    destroyResources();
}
void update(double time) {
    ImGui::Begin("Textured cone");
    ImGui::Text("Lab 4 - shadow mapping");
    ImGui::Text("Texture: assets/cone_texture.png");
    ImGui::SliderFloat("Rotation", &rotation_y, -3.14f, 3.14f);
    ImGui::Separator();
    ImGui::Text("Camera");
    ImGui::SliderFloat("Camera X",&camera_x,-5,5); ImGui::SliderFloat("Camera Y",&camera_y,-5,5); ImGui::SliderFloat("Camera Z",&camera_z,-8,8);
    ImGui::SliderFloat("Yaw",&camera_yaw,-3.14f,3.14f); ImGui::SliderFloat("Pitch",&camera_pitch,-1.5f,1.5f); ImGui::SliderFloat("FOV",&fov,0.3f,2.2f);
    ImGui::Separator();
    ImGui::Text("Directional light");
    ImGui::SliderFloat("Light X",&light_x,-1,1); ImGui::SliderFloat("Light Y",&light_y,-1,1); ImGui::SliderFloat("Light Z",&light_z,-1,1);
    ImGui::ColorEdit3("Light color",&light_r); ImGui::SliderFloat("Intensity",&light_intensity,0,2); ImGui::SliderFloat("Ambient",&ambient,0,1);
    ImGui::SliderFloat("Shininess",&shininess,1,128); ImGui::ColorEdit3("Specular",&spec_r);
    ImGui::Separator();
    ImGui::Text("Shadow mapping");
    ImGui::SliderFloat("Orthographic area", &shadow_area, 2.0f, 20.0f);
    ImGui::SliderFloat("Depth bias", &depth_bias, 0.0f, 4.0f);
    ImGui::End();
    (void)time;
}
void render(const graphics::internal::FrameData& fd) {
    auto& c=graphics::internal::context; if(fd.command_buffer==VK_NULL_HANDLE) return;
    SceneUniform u{};
    u.camera[0]=camera_x; u.camera[1]=camera_y; u.camera[2]=camera_z; u.camera[3]=camera_yaw;
    u.camera_projection[0]=camera_pitch; u.camera_projection[1]=fov;
    u.camera_projection[2]=c.swapchain_extent.height ? float(c.swapchain_extent.width)/float(c.swapchain_extent.height) : 1.0f;
    u.light_direction[0]=light_x; u.light_direction[1]=light_y; u.light_direction[2]=light_z; u.light_direction[3]=light_intensity;
    u.light_color[0]=light_r; u.light_color[1]=light_g; u.light_color[2]=light_b; u.light_color[3]=ambient;
    u.specular_shininess[0]=spec_r; u.specular_shininess[1]=spec_g; u.specular_shininess[2]=spec_b; u.specular_shininess[3]=shininess;
    u.rotation[0]=rotation_y;
    makeLightViewProjection(u.light_view_projection);
    std::memcpy(uniform_mapped,&u,sizeof(u));

    vkResetCommandBuffer(fd.command_buffer,0);
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    if(vkBeginCommandBuffer(fd.command_buffer,&begin)!=VK_SUCCESS) return;

    // Prepare shadow map for depth rendering.
    VkImageMemoryBarrier to_depth{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    to_depth.srcAccessMask=shadow_initialized ? VK_ACCESS_SHADER_READ_BIT : 0;
    to_depth.dstAccessMask=VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT|VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    to_depth.oldLayout=shadow_initialized ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED;
    to_depth.newLayout=VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    to_depth.srcQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED; to_depth.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
    to_depth.image=shadow_image; to_depth.subresourceRange={VK_IMAGE_ASPECT_DEPTH_BIT,0,1,0,1};
    vkCmdPipelineBarrier(fd.command_buffer,
        shadow_initialized ? VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT : VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
        VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT|VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
        0,0,nullptr,0,nullptr,1,&to_depth);

    VkRenderingAttachmentInfo depth_attachment{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    depth_attachment.imageView=shadow_view;
    depth_attachment.imageLayout=VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    depth_attachment.loadOp=VK_ATTACHMENT_LOAD_OP_CLEAR;
    depth_attachment.storeOp=VK_ATTACHMENT_STORE_OP_STORE;
    depth_attachment.clearValue.depthStencil={1.0f,0};
    VkRenderingInfo rendering{VK_STRUCTURE_TYPE_RENDERING_INFO};
    rendering.renderArea={{0,0},{SHADOW_MAP_SIZE,SHADOW_MAP_SIZE}};
    rendering.layerCount=1; rendering.pDepthAttachment=&depth_attachment;
    vkCmdBeginRendering(fd.command_buffer,&rendering);
    VkViewport shadow_vp{0.0f,0.0f,float(SHADOW_MAP_SIZE),float(SHADOW_MAP_SIZE),0.0f,1.0f};
    VkRect2D shadow_sc{{0,0},{SHADOW_MAP_SIZE,SHADOW_MAP_SIZE}};
    vkCmdSetViewport(fd.command_buffer,0,1,&shadow_vp);
    vkCmdSetScissor(fd.command_buffer,0,1,&shadow_sc);
    vkCmdSetDepthBias(fd.command_buffer,depth_bias,0.0f,1.0f);
    vkCmdBindPipeline(fd.command_buffer,VK_PIPELINE_BIND_POINT_GRAPHICS,shadow_pipeline);
    const uint32_t dynamic_offset=0;
    vkCmdBindDescriptorSets(fd.command_buffer,VK_PIPELINE_BIND_POINT_GRAPHICS,pipeline_layout,0,1,&descriptor_set,1,&dynamic_offset);
    VkDeviceSize offset=0;
    vkCmdBindVertexBuffers(fd.command_buffer,0,1,&vertex_buffer,&offset);
    vkCmdBindIndexBuffer(fd.command_buffer,index_buffer,0,VK_INDEX_TYPE_UINT32);
    vkCmdDrawIndexed(fd.command_buffer,index_count,1,0,0,0);
    vkCmdEndRendering(fd.command_buffer);

    // Make the generated depth map readable by sampler2DShadow.
    VkImageMemoryBarrier to_read{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    to_read.srcAccessMask=VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    to_read.dstAccessMask=VK_ACCESS_SHADER_READ_BIT;
    to_read.oldLayout=VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    to_read.newLayout=VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
    to_read.srcQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED; to_read.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
    to_read.image=shadow_image; to_read.subresourceRange={VK_IMAGE_ASPECT_DEPTH_BIT,0,1,0,1};
    vkCmdPipelineBarrier(fd.command_buffer,VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT|VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
        VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,0,0,nullptr,0,nullptr,1,&to_read);
    shadow_initialized=true;

    VkClearValue clears[2]{};
    clears[0].color.float32[0]=0.05f; clears[0].color.float32[1]=0.05f;
    clears[0].color.float32[2]=0.08f; clears[0].color.float32[3]=1.0f;
    clears[1].depthStencil.depth=1.0f;
    VkRenderPassBeginInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    rp.renderPass=c.render_pass; rp.framebuffer=fd.framebuffer; rp.renderArea.extent=c.swapchain_extent; rp.clearValueCount=2; rp.pClearValues=clears;
    vkCmdBeginRenderPass(fd.command_buffer,&rp,VK_SUBPASS_CONTENTS_INLINE);
    VkViewport vp{0,0,float(c.swapchain_extent.width),float(c.swapchain_extent.height),0,1};
    vkCmdSetViewport(fd.command_buffer,0,1,&vp);
    VkRect2D sc{{0,0},c.swapchain_extent}; vkCmdSetScissor(fd.command_buffer,0,1,&sc);
    vkCmdBindPipeline(fd.command_buffer,VK_PIPELINE_BIND_POINT_GRAPHICS,graphics_pipeline);
    vkCmdBindDescriptorSets(fd.command_buffer,VK_PIPELINE_BIND_POINT_GRAPHICS,pipeline_layout,0,1,&descriptor_set,1,&dynamic_offset);
    vkCmdBindVertexBuffers(fd.command_buffer,0,1,&vertex_buffer,&offset);
    vkCmdBindIndexBuffer(fd.command_buffer,index_buffer,0,VK_INDEX_TYPE_UINT32);
    vkCmdDrawIndexed(fd.command_buffer,index_count,1,0,0,0);
    vkCmdEndRenderPass(fd.command_buffer);
    vkEndCommandBuffer(fd.command_buffer);
}
} // namespace application
